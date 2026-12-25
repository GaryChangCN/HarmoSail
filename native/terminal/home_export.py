# SPDX-License-Identifier: GPL-2.0-only
"""Read the console user's home through directory descriptors. Never follow links."""
import base64
import hashlib
import heapq
import os
import signal
import stat
import time
import zipfile

PAGE = 80
WINDOW = 192 * 1024
DIRECTORY = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW


def supported(name, hidden):
    # A backslash or a drive prefix changes the destination on some ZIP readers.
    return (bool(name) and name not in ('.', '..') and (hidden or not name.startswith('.'))
            and not any(c in name for c in ('/', '\\', ':', '\0'))
            and name.isprintable())


def parts(path, hidden):
    if not isinstance(path, str) or not path or len(path) > 4096:
        raise ValueError('Invalid path')
    names = path.split('/')
    if not all(supported(n, hidden) for n in names):
        raise ValueError('Invalid path')
    return names


def home_dir():
    return os.open(os.path.expanduser('~'), DIRECTORY)


def list_home(path, hidden, after):
    if not isinstance(after, str) or (after and not supported(after, hidden)):
        raise ValueError('Invalid cursor')
    names = [] if path == '' else parts(path, hidden)
    fd = home_dir()
    try:
        for name in names:
            child = os.open(name, DIRECTORY, dir_fd=fd)
            os.close(fd)
            fd = child
        # Keep a bounded page even for large trees. Scan only this level.
        def entries():
            with os.scandir(fd) as files:
                for item in files:
                    if item.name <= after or not supported(item.name, hidden):
                        continue
                    if item.is_dir(follow_symlinks=False) or item.is_file(follow_symlinks=False):
                        yield item.name
        page = heapq.nsmallest(PAGE + 1, entries())
        result = []
        for name in page[:PAGE]:
            st = os.stat(name, dir_fd=fd, follow_symlinks=False)
            if stat.S_ISDIR(st.st_mode) or stat.S_ISREG(st.st_mode):
                result.append(dict(name=name, directory=stat.S_ISDIR(st.st_mode), size=st.st_size))
        return dict(entries=result, after=page[PAGE - 1] if len(page) > PAGE else '')
    finally:
        os.close(fd)


def selection(rules, hidden):
    """Represent an entire subtree with one decision, and index its exceptions."""
    if not isinstance(rules, list) or not rules:
        raise ValueError('Empty selection')
    decisions, children = {}, {}
    for rule in rules:
        if not isinstance(rule, dict) or type(rule.get('checked')) is not bool:
            raise ValueError('Invalid selection')
        path = rule.get('path')
        names = parts(path, hidden)
        if path in decisions:
            raise ValueError('Duplicate selection')
        decisions[path] = rule['checked']
        parent = ''
        for name in names:
            children.setdefault(parent, set()).add(name)
            parent = parent + '/' + name if parent else name
    if not any(decisions.values()):
        raise ValueError('Empty selection')
    return decisions, children


def write_archive(output, rules, hidden):
    decisions, children = selection(rules, hidden)
    skipped = 0
    count = 0

    def add(directory, name, parent, inherited):
        nonlocal count, skipped
        path = parent + '/' + name if parent else name
        take = decisions.get(path, inherited)
        if not take and path not in children:
            return
        if not supported(name, hidden):
            if hidden or not name.startswith('.'):
                skipped += 1
            return
        st = os.stat(name, dir_fd=directory, follow_symlinks=False)
        folder = stat.S_ISDIR(st.st_mode)
        if not folder and not stat.S_ISREG(st.st_mode):
            if path in decisions or path in children:
                raise ValueError('Selected item changed')
            skipped += 1
            return
        if not folder and path in children:
            raise ValueError('Directory changed')
        flags = DIRECTORY if folder else os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
        fd = os.open(name, flags, dir_fd=directory)
        try:
            current = os.fstat(fd)
            if not os.path.samestat(current, st) or current.st_mode != st.st_mode:
                raise ValueError('Item changed')
            entry = zipfile.ZipInfo(path + ('/' if folder else ''), time.localtime(
                min(max(st.st_mtime, 315619200), 4354732800))[:6])
            entry.external_attr = ((st.st_mode & 0o170777) << 16) | (0x10 if folder else 0)
            count += 1
            if folder:
                archive.writestr(entry, b'')
                visit(fd, path, take)
            else:
                entry.file_size = st.st_size
                entry.compress_type = zipfile.ZIP_DEFLATED
                with archive.open(entry, 'w') as stream:
                    remaining = st.st_size
                    while remaining:
                        data = os.read(fd, min(remaining, 65536))
                        if not data:
                            raise ValueError('Short read')
                        stream.write(data)
                        remaining -= len(data)
                final = os.fstat(fd)
                if (final.st_size, final.st_mtime_ns) != (st.st_size, st.st_mtime_ns):
                    raise ValueError('File changed while exporting')
        finally:
            os.close(fd)

    def visit(directory, parent, take):
        # A partial parent must not pull any of its unselected siblings into the ZIP.
        pending = children.get(parent, set()).copy()
        if take:
            with os.scandir(directory) as items:
                for item in items:
                    pending.discard(item.name)
                    add(directory, item.name, parent, True)
            if any(parent + '/' + n in children or decisions.get(parent + '/' + n, True) for n in pending):
                raise ValueError('Selected item disappeared')
        else:
            for name in sorted(pending):
                add(directory, name, parent, False)

    root = home_dir()
    try:
        with zipfile.ZipFile(output, 'w', allowZip64=True) as archive:
            visit(root, '', False)
            if not count:
                raise ValueError('Empty archive')
    finally:
        os.close(root)
    return skipped


class HomeExport:
    """Stream a single ZIP from a worker pipe. Bound outstanding bytes by receiver ACKs."""
    def __init__(self):
        self.pid = None
        self.token = None

    def stop(self):
        if self.pid is not None:
            try:
                os.kill(self.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            os.close(self.fd)
            os.waitpid(self.pid, 0)
            self.pid = self.token = None

    def request(self, cmd):
        token, action = cmd.get('token'), cmd.get('action')
        if type(token) is not int or token <= 0:
            raise ValueError('Invalid request')
        if action in ('cancel', 'ack'):
            if self.token == token:
                if action == 'cancel':
                    self.stop()
                else:
                    offset = cmd.get('offset')
                    if type(offset) is not int or not self.acked <= offset <= self.sent:
                        raise ValueError('Invalid offset')
                    self.acked = offset
            return
        hidden = cmd.get('hidden') is True
        if action == 'list':
            page = list_home(cmd.get('path'), hidden, cmd.get('after', ''))
            return dict(action='list', token=token, **page)
        if action != 'start' or self.pid is not None:
            raise ValueError('Unavailable')
        rules = cmd.get('rules')
        selection(rules, hidden)
        reader, writer = os.pipe()
        try:
            os.set_blocking(reader, False)
            pid = os.fork()
        except OSError:
            os.close(reader)
            os.close(writer)
            raise
        if not pid:
            try:
                os.close(reader)
                with os.fdopen(writer, 'wb', buffering=65536) as output:
                    skipped = write_archive(output, rules, hidden)
                os._exit(2 if skipped else 0)
            except BaseException:
                os._exit(1)
        os.close(writer)
        self.fd, self.pid, self.token = reader, pid, token
        self.sent = self.acked = 0
        self.digest = hashlib.sha256()

    def poll(self):
        if not self.pid or self.sent - self.acked >= WINDOW:
            return
        try:
            data = os.read(self.fd, min(24576, WINDOW - (self.sent - self.acked)))
        except BlockingIOError:
            return
        except OSError:
            result = dict(action='failed', token=self.token)
            self.stop()
            return result
        if data:
            result = dict(action='data', token=self.token, offset=self.sent,
                          data=base64.b64encode(data).decode('ascii'))
            self.sent += len(data)
            self.digest.update(data)
            return result
        _, status = os.waitpid(self.pid, 0)
        os.close(self.fd)
        token = self.token
        self.pid = self.token = None
        if not os.WIFEXITED(status) or os.WEXITSTATUS(status) not in (0, 2):
            return dict(action='failed', token=token)
        return dict(action='done', token=token, offset=self.sent, digest=self.digest.hexdigest(),
                    skipped=os.WEXITSTATUS(status) == 2)
