#!/usr/bin/env python3
"""Interleave actual TinyEMU and UML processes; keep all records private.

Measures the same unmodified DSH guest agent protocol on both backends.
No native-host command substitutes for a guest workload.
"""
import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import selectors
import shutil
import signal
import statistics
import subprocess
import threading
import time

EPOCH = '01' * 32
ENV = {'PATH': '/usr/local/bin:/usr/bin:/bin', 'HOME': '/workspace', 'LANG': 'C.UTF-8',
       'LC_ALL': 'C', 'PYTHONDONTWRITEBYTECODE': '1', 'PIP_DISABLE_PIP_VERSION_CHECK': '1'}


class Guest:
    def __init__(self, argv, env, log, stop_on_close=False):
        self.stop_on_close = stop_on_close
        self.log = log.open('wb')
        self.buffer = b''
        self.seq = 0
        self.job = 0
        self.started = time.monotonic()
        self.proc = subprocess.Popen(argv, env=env, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0,
                                     start_new_session=True)
        self.selector = selectors.DefaultSelector()
        self.selector.register(self.proc.stdout, selectors.EVENT_READ)
        self.memory = []
        self.stop_sampling = threading.Event()
        self.sampler = threading.Thread(target=self.sample, daemon=True)
        self.sampler.start()

    def sample(self):
        while not self.stop_sampling.is_set():
            point = {'seconds': time.monotonic() - self.started}
            for name in ('status', 'smaps_rollup'):
                try:
                    for line in Path(f'/proc/{self.proc.pid}/{name}').read_text().splitlines():
                        key, _, value = line.partition(':')
                        if key in ('VmRSS', 'VmHWM', 'Rss', 'Pss', 'Private_Dirty', 'Swap'):
                            point[key + '_KiB'] = int(value.strip().split()[0])
                except (OSError, ValueError):
                    pass
            self.memory.append(point)
            self.stop_sampling.wait(0.5)

    def next(self, deadline):
        while True:
            while b'\n' in self.buffer:
                line, self.buffer = self.buffer.split(b'\n', 1)
                if b'Kernel panic - not syncing:' in line:
                    raise RuntimeError('Guest kernel panic: ' + line.decode(errors='replace'))
                if not line.startswith(b'DSHG1 '):
                    continue
                event = json.loads(line[6:])
                self.seq += 1
                assert event['epoch'] == EPOCH and event['seq'] == self.seq, event
                return event
            if time.monotonic() >= deadline:
                raise TimeoutError('Guest protocol deadline expired')
            if self.selector.select(min(0.2, max(0, deadline - time.monotonic()))):
                chunk = os.read(self.proc.stdout.fileno(), 65536)
                if not chunk:
                    raise RuntimeError(f'Guest closed console; host status {self.proc.poll()}')
                self.log.write(chunk)
                self.log.flush()
                self.buffer += chunk

    def send(self, operation, **fields):
        self.proc.stdin.write((json.dumps(dict(v=1, epoch=EPOCH, op=operation, **fields)) + '\n').encode())

    def command(self, argv, expected=None, exit_code=0, timeout=300):
        self.job += 1
        start = time.monotonic()
        self.send('start', job=self.job, argv=argv, cwd='/workspace', env=ENV)
        self.send('stdin-end', job=self.job)
        output = {'stdout': bytearray(), 'stderr': bytearray()}
        ended = set()
        started = False
        while True:
            event = self.next(start + timeout)
            assert event.get('job') == self.job, event
            kind = event['kind']
            if kind == 'started':
                started = True
            elif kind == 'data':
                stream = event['stream']
                data = base64.b64decode(event['data'], validate=True)
                assert stream not in ended and int(event['offset']) == len(output[stream]), event
                output[stream].extend(data)
                self.send('ack', job=self.job, stream=stream, through=str(len(output[stream])))
            elif kind == 'eof':
                assert event['stream'] not in ended, event
                ended.add(event['stream'])
            elif kind == 'failed':
                raise RuntimeError(f'Guest job failed: {event}')
            elif kind == 'complete':
                duration = time.monotonic() - start
                assert started and ended == {'stdout', 'stderr'}, event
                assert event['exitCode'] == exit_code, (event, output)
                result = {k: bytes(v).decode() for k, v in output.items()}
                if expected is not None:
                    assert result['stdout'] == expected, result
                return dict(seconds=duration, exit_code=event['exitCode'], **result)

    def close(self):
        self.send('close')
        event = self.next(time.monotonic() + 60)
        assert event['kind'] == 'closed' and event['rootfsSync'] is True, event
        if self.stop_on_close:
            # EOF tells the Node adapter to requestStop and await native join,
            # matching DSH's explicit close protocol instead of waiting for HTIF.
            self.proc.stdin.close()
        deadline = time.monotonic() + 60
        while self.proc.poll() is None:
            if time.monotonic() >= deadline:
                raise TimeoutError('Backend host did not exit after guest close')
            if self.selector.select(.2):
                self.log.write(os.read(self.proc.stdout.fileno(), 65536))
        assert self.proc.returncode == 0, self.proc.returncode
        self.log.write(self.proc.stdout.read())

    def dispose(self):
        if self.proc.poll() is None:
            os.killpg(self.proc.pid, signal.SIGTERM)
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                os.killpg(self.proc.pid, signal.SIGKILL)
                self.proc.wait()
        self.stop_sampling.set()
        self.sampler.join()
        self.selector.close()
        self.proc.stdin.close()
        self.proc.stdout.close()
        self.log.close()


def workloads():
    cpu = 'import json,hashlib; x=[{"i":i,"square":i*i} for i in range(10000)]; s=json.dumps(x,sort_keys=True).encode(); print(hashlib.sha256(s).hexdigest())'
    expected = hashlib.sha256(json.dumps([{'i': i, 'square': i*i} for i in range(10000)], sort_keys=True).encode()).hexdigest() + '\n'
    return [
        ('shell_children_100', ['sh', '-c', 'i=0; while [ "$i" -lt 100 ]; do /bin/sh -c ":" || exit; i=$((i+1)); done; echo 100'], '100\n'),
        ('python_start', ['python3', '-c', 'print(6*7)'], '42\n'),
        ('python_json_hash', ['python3', '-c', cpu], expected),
        ('git_local', ['sh', '-c', 'set -e; rm -rf repo; git init -q repo; cd repo; git config user.name Fixture; git config user.email fixture@example.invalid; printf "alpha\\nbeta\\n" > data; git add data; git commit -qm fixture; test "$(git rev-list --count HEAD)" = 1; git show HEAD:data'], 'alpha\nbeta\n'),
        ('gh_version', ['gh', '--version'], None),
        ('pip_offline', ['sh', '-c', 'set -e; rm -rf installed; python3 -m pip install --no-index --no-compile --no-deps --target /workspace/installed /workspace/comparison_fixture-1.0-py3-none-any.whl >/tmp/pip.log 2>&1; PYTHONPATH=/workspace/installed python3 -c "import comparison_fixture; print(comparison_fixture.VALUE)"'], '42\n'),
    ]


def main():
    p = argparse.ArgumentParser()
    for name in ('dsh-source', 'work', 'uml', 'output'):
        p.add_argument('--' + name, type=Path, required=True)
    p.add_argument('--repeats', type=int, default=3)
    p.add_argument('--backend', choices=('both', 'tinyemu', 'harmosail'), default='both')
    p.add_argument('--smoke', action='store_true', help='Only boot, inventory, exit-status and clean-close checks')
    a = p.parse_args()
    assert 1 <= a.repeats <= 20
    a.output.mkdir(parents=True, exist_ok=True)
    metadata = dict(scope='Linux ARM64 runner pre-evaluation; not HarmonyOS',
                    host=subprocess.check_output(['uname', '-a'], text=True).strip(),
                    cpu=Path('/proc/cpuinfo').read_text(), vcpus=1, guest_ram_mib=256,
                    node=subprocess.check_output(['node', '--version'], text=True).strip(),
                    tinyemu_node_flags=['--jitless'],
                    filesystem='ext4 sync,noatime; GPT partition on UML, raw disk on TinyEMU',
                    cold='fresh process and disposable seed copy, host caches dropped before launch',
                    boot_boundary='Popen to identical Python guest agent opened event',
                    memory='whole backend host process including Node for TinyEMU; sampled every 0.5 s',
                    exclusions=['production Debian startup', 'first installation/unpacking', 'network performance',
                                'authenticated gh API', 'long-duration stability', 'HarmonyOS device'],
                    source=subprocess.check_output(['git', 'rev-parse', 'HEAD'], text=True).strip(),
                    cpu_affinity=sorted(os.sched_getaffinity(0)))
    (a.output / 'host.json').write_text(json.dumps(metadata, indent=2) + '\n')
    samples = []
    failed = False
    for trial in range(a.repeats):
        order = ['tinyemu', 'harmosail'] if trial % 2 == 0 else ['harmosail', 'tinyemu']
        if a.backend != 'both':
            order = [a.backend]
        for backend in order:
            label = f'{trial+1}-{backend}'
            directory = a.work / label
            directory.mkdir()
            record = dict(trial=trial+1, backend=backend, status='failed', commands=[])
            guest = None
            try:
                env = os.environ.copy()
                if backend == 'tinyemu':
                    disk = directory / 'root.ext4'
                    subprocess.run(['cp', '--reflink=auto', a.work / 'riscv64.ext4', disk], check=True)
                    cfg = dict(version=1, machine='riscv64', memory_size=256,
                               bios=str(a.work / 'bbl64.bin'), kernel=str(a.work / 'kernel-riscv64.bin'),
                               cmdline='console=hvc0 root=/dev/vda rw init=/sbin/init',
                               drive0={'file': str(disk)})
                    config = directory / 'guest.cfg'
                    config.write_text(json.dumps(cfg))
                    argv = ['node', '--jitless', str(Path(__file__).with_name('tinyemu-console.mjs')),
                            str(a.dsh_source), str(a.work / 'native'), str(config)]
                else:
                    disk = directory / 'harmosail-vm-comparison.img'
                    subprocess.run(['cp', '--reflink=auto', a.work / 'harmosail.img', disk], check=True)
                    env.update(HARMOSAIL_TEST_STARTER=disk.name, HARMOSAIL_DATA_DIR=str(directory),
                               HARMOSAIL_TEST_BOOT_OPTION='single-cpu')
                    argv = [str(a.uml / 'run-full'), str(a.uml / 'pure/libharmosail_linux.so')]
                subprocess.run(['sudo', 'sh', '-c', 'sync; echo 3 > /proc/sys/vm/drop_caches'], check=True)
                guest = Guest(argv, env, a.output / (label + '.log'), stop_on_close=backend == 'tinyemu')
                opened = guest.next(guest.started + 300)
                assert opened['kind'] == 'opened', opened
                record['boot_seconds'] = time.monotonic() - guest.started
                info = guest.command(['sh', '-c', 'uname -m; uname -r; cat /etc/alpine-release; python3 --version; git --version; gh --version; python3 -m pip --version; cat /proc/mounts; cat /proc/meminfo; cat /sys/devices/system/cpu/online'])
                record['guest_inventory'] = info
                guest.command(['sh', '-c', 'test "$(cat /sys/devices/system/cpu/online)" = 0 && echo ONE_CPU'], 'ONE_CPU\n')
                check = guest.command(['sh', '-c', 'printf out; printf err >&2; exit 7'], 'out', 7)
                assert check['stderr'] == 'err', check
                for repetition in range(0 if a.smoke else 3):
                    for name, argv, expected in workloads():
                        result = guest.command(argv, expected)
                        if name == 'gh_version':
                            assert result['stdout'].startswith('gh version '), result
                        record['commands'].append(dict(name=name, repetition=repetition+1, **result))
                guest.close()
                record['status'] = 'passed'
            except Exception as error:
                record['error'] = f'{type(error).__name__}: {error}'
                failed = True
            finally:
                if guest:
                    guest.dispose()
                    record['memory_samples'] = guest.memory
                    record['host_exit_code'] = guest.proc.returncode
                samples.append(record)
                (a.output / 'results.json').write_text(json.dumps(samples, indent=2) + '\n')
                shutil.rmtree(directory)
    summary = {}
    for backend in ('tinyemu', 'harmosail'):
        group = [x for x in samples if x['backend'] == backend]
        metrics = {'boot': [x['boot_seconds'] for x in group if 'boot_seconds' in x]}
        for name, _, _ in workloads():
            metrics[name] = [c['seconds'] for x in group for c in x['commands'] if c['name'] == name]
        summary[backend] = dict(passed=sum(x['status'] == 'passed' for x in group), total=len(group),
                               metrics={k: dict(n=len(v), minimum=min(v), median=statistics.median(v), maximum=max(v))
                                        for k, v in metrics.items() if v})
    (a.output / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    if failed:
        raise SystemExit('At least one backend trial failed; inspect sealed records')


if __name__ == '__main__':
    main()
