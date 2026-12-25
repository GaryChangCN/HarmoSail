#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Use only synthetic homes, the packaged broker and inert installer fixtures."""
import base64
import hashlib
import io
import json
import os
from pathlib import Path
import random
import selectors
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'native/terminal'))
import home_export as home
import optional_tools as tools


def choose(path, checked=True):
    return dict(path=path, checked=checked)


class HomeTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name, 'home')
        env = patch.dict(os.environ, HOME=str(self.root))
        env.start()
        self.addCleanup(env.stop)
        (self.root / '工作/资料/empty').mkdir(parents=True)
        (self.root / '工作/资料/中文 file.txt').write_text('合成样本')
        (self.root / '工作/其他').mkdir()
        (self.root / '工作/其他/sibling').write_bytes(b'do not include')
        (self.root / '工作/资料/.hidden').write_bytes(b'invisible')
        (self.root / '工作/资料/empty.txt').touch()
        (self.root / '工作/资料/script').write_bytes(b'echo hello')
        (self.root / '工作/资料/script').chmod(0o755)
        (self.root / '工作/资料/link').symlink_to(self.root.parent)
        os.mkfifo(self.root / '工作/资料/pipe')
        (self.root.parent / 'outside').write_bytes(b'outside')

    def archive(self, rules, hidden=False):
        stream = io.BytesIO()
        skipped = home.write_archive(stream, rules, hidden)
        z = zipfile.ZipFile(stream)
        self.addCleanup(z.close)
        self.assertIsNone(z.testzip())
        self.assertEqual(len(z.namelist()), len(set(z.namelist())))
        return z, skipped

    def test_only_selected_subtree_retains_parents_and_empty_dirs(self):
        z, skipped = self.archive([choose('工作/资料')])
        self.assertEqual(set(z.namelist()), {'工作/', '工作/资料/', '工作/资料/empty/',
                         '工作/资料/中文 file.txt', '工作/资料/script', '工作/资料/empty.txt'})
        self.assertEqual(z.read('工作/资料/中文 file.txt').decode(), '合成样本')
        self.assertEqual(z.getinfo('工作/资料/script').external_attr >> 16, 0o100755)
        self.assertEqual(skipped, 2)

    def test_nested_exclusions_and_reselection(self):
        z, _ = self.archive([choose('工作'), choose('工作/资料', False),
                             choose('工作/资料/empty.txt'), choose('工作/资料/.hidden')], hidden=True)
        self.assertEqual(set(z.namelist()), {'工作/', '工作/资料/', '工作/资料/.hidden', '工作/资料/empty.txt',
                         '工作/其他/', '工作/其他/sibling'})

    def test_rejects_invalid_selection_and_replaced_links(self):
        for rules in ([], None, [choose('')], [choose('a/../outside')], [choose('工作/资料/.hidden')],
                      [choose('/absolute')], [choose('../outside')], [choose('C:\\bad')], [choose('bad\nname')],
                      [choose('工作/资料/link/outside')], [choose('工作/资料/pipe')], [choose('工作/资料/link')],
                      [choose('工作'), choose('工作')], [choose('工作', 1)], [choose('gone')]):
            with self.subTest(rules=rules), self.assertRaises((ValueError, OSError)):
                self.archive(rules)
        for path in ('..', '/absolute', '工作/资料/link', '工作/资料/../其他', '工作/资料/.hidden'):
            with self.assertRaises((ValueError, OSError)):
                home.list_home(path, False, '')
        path = self.root / '工作/资料/empty.txt'
        path.unlink()
        path.symlink_to(self.root.parent / 'outside')
        with self.assertRaises((ValueError, OSError)):
            self.archive([choose('工作/资料/empty.txt')])

    def test_paging_and_hidden_switch(self):
        for i in range(home.PAGE + 1):
            (self.root / ('file%03d' % i)).touch()
        first = home.list_home('', False, '')
        second = home.list_home('', False, first['after'])
        self.assertEqual(len(first['entries']), home.PAGE)
        self.assertEqual(second['after'], '')
        names = [item['name'] for item in first['entries'] + second['entries']]
        self.assertEqual(names, sorted(p.name for p in self.root.iterdir()))
        for hidden in (False, True):
            names = [e['name'] for e in home.list_home('工作/资料', hidden, '')['entries']]
            self.assertNotIn('pipe', names)
            self.assertNotIn('link', names)
            self.assertEqual('.hidden' in names, hidden)

    def test_bundled_agent_stream_cancel_and_reuse(self):
        # Execute the exact payload shipped to Debian by TerminalSessions.
        text = (ROOT / 'entry/src/main/ets/input/TerminalAgent.ts').read_text()
        payload = text.split("terminalAgent = '", 1)[1].split("'", 1)[0]
        data = random.Random(741).randbytes(home.WINDOW * 2 + 117)
        (self.root / 'random.bin').write_bytes(data)
        broker = subprocess.Popen([sys.executable, '-u', '-c',
            'import sys,zlib,base64;exec(zlib.decompress(base64.b64decode(sys.stdin.buffer.readline())))'],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=self.root)
        selector = selectors.DefaultSelector()
        selector.register(broker.stdout, selectors.EVENT_READ)
        pending = bytearray()

        def send(**request):
            broker.stdin.write(json.dumps(request).encode() + b'\n')
            broker.stdin.flush()

        def event(kind):
            while True:
                if b'\n' not in pending:
                    self.assertTrue(selector.select(15), 'broker timeout')
                    block = os.read(broker.stdout.fileno(), 65536)
                    self.assertTrue(block, 'unexpected broker exit')
                    pending.extend(block)
                    continue
                line, _, rest = pending.partition(b'\n')
                pending[:] = rest
                self.assertTrue(line.startswith(b'\x1eHS1 '))
                value = json.loads(line[5:])
                if value['kind'] == kind:
                    return value

        def reply(token):
            while True:
                part = event('home')['home']
                if part['token'] == token:
                    return part

        try:
            broker.stdin.write(payload.encode() + b'\n')
            broker.stdin.flush()
            event('ready')
            send(op='home', action='list', token=1, path='工作')
            self.assertEqual(len(reply(1)['entries']), 2)
            send(op='home', action='list', token=2, path='../')
            self.assertEqual(reply(2)['action'], 'failed')
            send(op='home', action='start', token=3, rules=[choose('random.bin')])
            count = 0
            while count < home.WINDOW:
                part = reply(3)
                self.assertEqual(part['offset'], count)
                count += len(base64.b64decode(part['data']))
            self.assertEqual(count, home.WINDOW)
            # A stalled archive must not stop unrelated session commands.
            send(op='system_info')
            self.assertIn('info', event('system_info'))
            send(op='home', action='cancel', token=3)
            send(op='home', action='start', token=4, rules=[choose('random.bin')])
            send(op='home', action='cancel', token=3)
            received = bytearray()
            while True:
                part = reply(4)
                self.assertEqual(part['offset'], len(received))
                if part['action'] == 'done':
                    self.assertEqual(part['digest'], hashlib.sha256(received).hexdigest())
                    break
                self.assertEqual(part['action'], 'data')
                received.extend(base64.b64decode(part['data'], validate=True))
                send(op='home', action='ack', token=4, offset=len(received))
            with zipfile.ZipFile(io.BytesIO(received)) as z:
                self.assertEqual(z.read('random.bin'), data)
            send(op='home', action='start', token=5, rules=[choose('missing')])
            # Even an aborted ZIP may write its central directory before the
            # worker reports failure. No data frame is a success signal.
            last = reply(5)
            while last['action'] == 'data':
                last = reply(5)
            self.assertEqual(last['action'], 'failed')
            send(op='tools')
            self.assertTrue(set(event('tools')['installed']).issubset(tools.PACKAGES))
            send(op='install', id='1', packages=['no-such-package'], cols=60, rows=20)
            self.assertEqual(event('error')['message'], 'Invalid optional packages')
        finally:
            selector.close()
            broker.stdin.close()
            try:
                broker.wait(5)
            except subprocess.TimeoutExpired:
                broker.kill()
                broker.wait()
            broker.stderr.close()
            broker.stdout.close()
        self.assertEqual(broker.returncode, 0)
        self.assertEqual((self.root / 'random.bin').read_bytes(), data)


class OptionalToolsTest(unittest.TestCase):
    def test_install_list_and_argv(self):
        for bad in ([], ['tmux', 'tmux'], ['--force'], ['other'], 'vim', ['vim htop'], [1], [None]):
            with self.assertRaises(ValueError):
                tools.install_command(bad)
        cmd = tools.install_command(['tree', 'vim'])
        self.assertEqual(cmd[-2:], ['tree', 'vim'])
        self.assertIn('install --no-install-recommends --no-remove --no-upgrade "$@"', cmd[2])
        self.assertNotIn(' -y', cmd[2])
        self.assertNotIn('tree', cmd[2])

    def test_installed_state(self):
        with patch('optional_tools.subprocess.Popen') as run:
            query = tools.ToolQuery()
            query.start()
            query.start()
            run.assert_called_once()
            run.return_value.poll.return_value = None
            self.assertIsNone(query.poll())
            run.return_value.poll.return_value = 1
            run.return_value.stdout.read.return_value = 'tmux install ok installed\nvim deinstall ok config-files\n'
            self.assertEqual(query.poll()['installed'], ['tmux'])
            self.assertIsNone(query.process)
            query.start()
            run.return_value.poll.return_value = 2
            self.assertIn('message', query.poll())
            query.start()
            query.deadline = 0
            run.return_value.poll.return_value = None
            self.assertIn('message', query.poll())
            run.return_value.kill.assert_called_once()


if __name__ == '__main__':
    unittest.main()
