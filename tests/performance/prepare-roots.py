#!/usr/bin/env python3
"""Create disposable, version-aligned Alpine fixtures for real backend tests.

These are command-test roots, not either application's production disk image.
No archive install scripts run. Inputs are fixed by SHA-256 before extraction.
"""
import concurrent.futures
import hashlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import zlib
import zipfile
import base64


def extract(archive, root):
    def replacing_links(member, destination):
        target = root / member.name
        # APK updates can replace an absolute Linux symlink (e.g. cert.pem).
        # Remove only the leaf inside this root, never follow it on the host.
        if not member.isdir() and target.parent.resolve().is_relative_to(root) and target.is_symlink():
            target.unlink()
        return tarfile.tar_filter(member, destination)
    archive.extractall(root, filter=replacing_links)


source, work, records = map(lambda x: Path(x).resolve(), sys.argv[1:])
lock = json.loads(Path(__file__).with_name('inputs.json').read_text())
inputs = work / 'inputs'
inputs.mkdir()


def fetch(item):
    target = inputs / item['id']
    subprocess.run(['curl', '-fsSL', '--retry', '3', '--connect-timeout', '20',
                    '--max-time', '240', item['url'], '-o', target], check=True)
    assert hashlib.sha256(target.read_bytes()).hexdigest() == item['sha256'], item['id']


with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
    list(pool.map(fetch, lock))
shutil.copyfile(Path(__file__).with_name('inputs.json'), records / 'inputs.json')
with tarfile.open(inputs / 'bellard-disk') as archive:
    for name in ('bbl64.bin', 'kernel-riscv64.bin'):
        (work / name).write_bytes(archive.extractfile('diskimage-linux-riscv-2018-09-23/' + name).read())

# Identical agent and init sequence, with a fixed test epoch and no App mounts.
agent = source / 'runtime/ohos/linux/guest-agent.py'
init = '''#!/bin/sh
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc || exit 1
mount -o remount,sync,noatime / || exit 1
mount -t sysfs sys /sys || exit 1
mkdir -p /dev/pts /run
mount -t devpts devpts /dev/pts || exit 1
mount -t tmpfs -o mode=1777 tmpfs /tmp || exit 1
hostname comparison
/usr/bin/python3 -u /usr/local/lib/dsh/guest-agent.py --epoch EPOCH || exit 1
/bin/busybox poweroff -f
'''.replace('EPOCH', '01' * 32)
identities = {}
for arch in ('aarch64', 'riscv64'):
    root = work / (arch + '-root')
    root.mkdir()
    root.chmod(0o755)
    selected = [x for x in lock if x.get('arch') == arch]
    base = next(x for x in selected if x['kind'] == 'root')
    with tarfile.open(inputs / base['id']) as archive:
        extract(archive, root)
    for item in selected:
        if item['kind'] != 'apk':
            continue
        rest = (inputs / item['id']).read_bytes()
        members = []
        while rest:
            decoder = zlib.decompressobj(31)
            members.append(decoder.decompress(rest) + decoder.flush())
            rest = decoder.unused_data
        assert len(members) == 3, item['id']
        with tarfile.open(fileobj=io.BytesIO(members[2])) as archive:
            # The lock identifies trusted Alpine packages. tar filter refuses
            # paths outside root while retaining Linux's absolute symlinks.
            extract(archive, root)
    (root / 'usr/local/lib/dsh').mkdir(parents=True, exist_ok=True)
    shutil.copyfile(agent, root / 'usr/local/lib/dsh/guest-agent.py')
    for name in ('sbin/init',):
        target = root / name
        target.unlink(missing_ok=True)
        target.write_text(init)
        target.chmod(0o755)
    (root / 'workspace').mkdir(exist_ok=True)
    (root / 'workspace').chmod(0o777)
    (root / 'workspace/needle.txt').write_text('alpha\nbeta needle\ngamma\n')
    # A deterministic, dependency-free wheel isolates pip from public networks.
    wheel = root / 'workspace/comparison_fixture-1.0-py3-none-any.whl'
    entries = {
        'comparison_fixture.py': b'VALUE = 42\n',
        'comparison_fixture-1.0.dist-info/METADATA': b'Metadata-Version: 2.1\nName: comparison-fixture\nVersion: 1.0\n',
        'comparison_fixture-1.0.dist-info/WHEEL': b'Wheel-Version: 1.0\nGenerator: backend-comparison\nRoot-Is-Purelib: true\nTag: py3-none-any\n',
    }
    record = ''.join(f'{name},sha256={base64.urlsafe_b64encode(hashlib.sha256(data).digest()).decode().rstrip("=")},{len(data)}\n'
                     for name, data in entries.items())
    entries['comparison_fixture-1.0.dist-info/RECORD'] = (record + 'comparison_fixture-1.0.dist-info/RECORD,,\n').encode()
    with zipfile.ZipFile(wheel, 'w') as archive:
        for name, data in entries.items():
            archive.writestr(zipfile.ZipInfo(name, (2020, 1, 1, 0, 0, 0)), data)
    wheel.chmod(0o644)
    image = work / (arch + '.ext4')
    with image.open('wb') as stream:
        stream.truncate(512 * 1024 * 1024)
    subprocess.run(['mke2fs', '-q', '-F', '-t', 'ext4', '-b', '4096',
                    '-O', '^metadata_csum_seed,^orphan_file',
                    '-E', 'lazy_itable_init=0,lazy_journal_init=0', '-d', root, image], check=True)
    identities[arch] = {'seed_sha256': hashlib.sha256(image.read_bytes()).hexdigest(),
                        'packages': [{k: x[k] for k in ('name', 'version', 'sha256')}
                                     for x in selected if x['kind'] == 'apk']}
    if arch == 'aarch64':
        disk = work / 'harmosail.img'
        with disk.open('wb') as stream:
            stream.truncate(516 * 1024 * 1024)
        subprocess.run(['sgdisk', '-o', '-n', '1:2048:+512M', '-t', '1:8300', disk], check=True)
        with image.open('rb') as inp, disk.open('r+b') as out:
            out.seek(1024 * 1024)
            shutil.copyfileobj(inp, out)
        identities[arch]['gpt_seed_sha256'] = hashlib.sha256(disk.read_bytes()).hexdigest()
    shutil.rmtree(root)
(records / 'roots.json').write_text(json.dumps(dict(
    agent_sha256=hashlib.sha256(agent.read_bytes()).hexdigest(), roots=identities,
    scope='Synthetic Alpine roots, not production Debian or DSH installation'), indent=2) + '\n')
