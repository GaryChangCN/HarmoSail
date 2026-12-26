// SPDX-License-Identifier: GPL-2.0-only
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
import { runInNewContext } from 'node:vm';
import { capacityPlan, capacityRequest, overlaySizes } from '../entry/src/main/ets/storage/OverlayCapacity.ts';

import { installedDesktop } from '../entry/src/main/ets/storage/InstalledDesktop.ts';

const disk = 'harmosail-vm-test.erofs';
const other = 'harmosail-vm-second.erofs';

// Exercise the page's actual startup handlers with the native launch recorded.
const page = readFileSync(new URL('../entry/src/main/ets/pages/UmlBoot.ets', import.meta.url), 'utf8');
const handlers = ['startNative', 'resolveResize', 'onBackPress', 'manageLinux'].map(name => {
  const start = page.indexOf(' ' + name + '(');
  assert.notEqual(start, -1);
  return page.slice(start, page.indexOf('\n  }', start) + 4);
}).join('\n');
const startup = stripTypeScriptTypes('class Boot { ' + handlers + ' } new Boot()');

function bootFixture(current, target) {
  const calls = [];
  const boot = runInNewContext(startup, {
    capacityPlan, volumePath: dir => dir, BuildProfile: { DEBUG: false }, setInterval: () => 1,
    startSpaceNotice: () => boot.lowSpace ? 'low space' : '',
    guest: { terminalStart: (_dir, _memory, size, image, _test, _cpus, resizeFrom) => {
      calls.push({ image, size, resizeFrom });
    } }
  });
  return Object.assign(boot, {
    calls, volume: {}, timer: -1, attached: true, pendingResize: '', nextDisk: disk, current,
    overlayRequest: capacityRequest(disk, current, target), rootCapacity: target,
    overlaySize: () => boot.current, getUIContext: () => ({ getHostContext: () => ({}) })
  });
}

test('cancelling maintenance keeps the settings page and running Linux session', () => {
  const boot = bootFixture(2048, 4096);
  let dialog;
  let shutdowns = 0;
  Object.assign(boot, {
    active: true, settings: true, maintenanceNext: false,
    sessions: { ready: true, powerOff: () => shutdowns++ },
    getUIContext: () => ({ showAlertDialog: options => { dialog = options; } })
  });
  boot.manageLinux();
  assert.equal(dialog.secondaryButton.value, '关机并管理磁盘');
  dialog.primaryButton.action();
  assert.equal(boot.settings, true);
  assert.equal(boot.maintenanceNext, false);
  assert.equal(shutdowns, 0);
  assert.equal(boot.overlayRequest, capacityRequest(disk, 2048, 4096));

  boot.sessions.ready = false;
  boot.manageLinux();
  assert.equal(dialog.secondaryButton.value, '强制重启鸿舟');
  dialog.primaryButton.action();
  assert.equal(boot.settings, true);
  assert.equal(shutdowns, 0);

  boot.sessions.ready = true;
  boot.manageLinux();
  dialog.secondaryButton.action();
  assert.equal(boot.settings, false);
  assert.equal(boot.maintenanceNext, true);
  assert.equal(shutdowns, 1);
});

test('resize waits for explicit confirmation and starts at most once', () => {
  for (const [current, target] of [[8192, 2048], [8192, 4096], [4096, 2048], [2048,8192], [4096,8192]]) {
    const boot = bootFixture(current, target);
    boot.startNative();
    boot.startNative();
    assert.equal(boot.overlayRequest, '');
    assert.equal(boot.resizeTarget, target);
    assert.deepEqual(boot.calls, []);
    boot.resolveResize(true);
    boot.resolveResize(true);
    assert.deepEqual(boot.calls, [{ image: disk, size: target, resizeFrom: current }]);
  }
});

test('cancel and system back discard the request and boot the original capacity', () => {
  for (const back of [false, true]) {
    const boot = bootFixture(8192, 2048);
    boot.startNative();
    if (back) assert.equal(boot.onBackPress(), true);
    else boot.resolveResize(false);
    assert.equal(boot.pendingResize, '');
    assert.equal(boot.overlayRequest, '');
    boot.resolveResize(true);
    assert.deepEqual(boot.calls, [{ image: disk, size: 8192, resizeFrom: 0 }]);
  }
});

test('a stale, interrupted or blocked confirmation never starts a shrink', () => {
  for (const change of [{ nextDisk: other }, { current: 4096 }, { lowSpace: true }, { attached: false }]) {
    const boot = bootFixture(8192, 2048);
    boot.startNative();
    Object.assign(boot, change);
    boot.resolveResize(true);
    if (!boot.attached || boot.lowSpace) assert.deepEqual(boot.calls, []);
    else assert.deepEqual(boot.calls, [{ image: boot.nextDisk, size: boot.current, resizeFrom: 0 }]);
    if (boot.lowSpace) {
      boot.lowSpace = false;
      boot.startNative();
      assert.deepEqual(boot.calls, [{ image: disk, size: 8192, resizeFrom: 0 }]);
    }
  }
});

test('ordinary starts do not prompt', () => {
  for (const [current, target] of [[8192, 8192], [4096, 4096], [0, 0]]) {
    const boot = bootFixture(current, target);
    boot.startNative();
    assert.deepEqual(boot.calls, [{ image: disk, size: target, resizeFrom: 0 }]);
  }
});

test('all disk size transitions, reselecting the current size and cancelling', () => {
  for (const current of overlaySizes) {
    for (const target of overlaySizes) {
      const saved = capacityRequest(disk, current, target);
      assert.equal(saved === '', current === target);
      assert.deepEqual(capacityPlan(disk, current, saved, 8192),
        { target, resizeFrom: current !== target ? current : 0 });
      // A completed operation must not repeat, even if preferences lag behind.
      assert.deepEqual(capacityPlan(disk, target, saved, 8192), { target, resizeFrom: 0 });
      assert.deepEqual(capacityPlan(disk, current, '', target), { target: current, resizeFrom: 0 });
    }
  }
});

test('a shrink cannot be inferred from a stale default, another image or an invalid request', () => {
  for (const stale of [capacityRequest(other, 8192, 2048), capacityRequest(disk, 4096, 2048),
                        disk + '|8192|1', disk + '|8192|2048 ', '2048', '']) {
    assert.deepEqual(capacityPlan(disk, 8192, stale, 2048), { target: 8192, resizeFrom: 0 });
  }
  assert.equal(capacityRequest(disk, 8192, 3072), '');
  assert.equal(capacityRequest(disk + '.img', 8192, 2048), '');
  assert.deepEqual(capacityPlan(disk, 0, '', 8192), { target: 0, resizeFrom: 0 });
  assert.deepEqual(capacityPlan(other, 0, capacityRequest(disk, 2048, 8192), 8192),
    { target: 0, resizeFrom: 0 });
  assert.deepEqual(capacityPlan(other, 3072, '', 8192), { target: 0, resizeFrom: 0 });
  assert.deepEqual(capacityPlan('', 4096, '', 1024), { target: 1024, resizeFrom: 0 });
  assert.deepEqual(capacityPlan('test.android', 8192, '', 0), { target: 0, resizeFrom: 0 });
});

test('repeated changes leave only the final choice and selecting the current size clears it', () => {
  for (const current of overlaySizes) {
    let pending = '';
    for (let i = 0; i < 1000; ++i) {
      const target = overlaySizes[i % overlaySizes.length];
      pending = capacityRequest(disk, current, target);
      assert.equal(capacityPlan(disk, current, pending, 0).target, target);
      assert.equal(capacityPlan(other, current, pending, 0).target, current);
    }
    pending = capacityRequest(disk, current, current);
    assert.equal(pending, '');
    assert.deepEqual(capacityPlan(disk, current, pending, 0), { target: current, resizeFrom: 0 });
  }
});

test('upgrade pins the installed base, including older GPT and layered disks', () => {
  const gpt = 'harmosail-vm-legacy.img';
  const known = [disk, other, gpt];
  for (const image of known) {
    assert.equal(installedDesktop([image], image, known, true, false), image);
    assert.equal(installedDesktop([image], '', known, false, false), image);
  }
  for (const suffix of ['.state.ext4', '.known', '.volumes', '.projects.ext4']) {
    // A missing counterpart must go to inspection, never to fresh extraction.
    assert.equal(installedDesktop([disk + suffix], '', known, true, false), disk);
  }
  assert.equal(installedDesktop([], '', known, false, false), undefined);
  assert.equal(installedDesktop([], disk, known, false, false), disk);
  assert.throws(() => installedDesktop([disk, other], '', known, false, false));
  assert.throws(() => installedDesktop([], '', known, true, false));
  assert.throws(() => installedDesktop([], 'missing.img', known, false, false));
  assert.throws(() => installedDesktop(['harmosail-data.ext4'], '', known, false, false));
  assert.equal(installedDesktop(['harmosail-data.ext4', 'harmosail-alpine.ext4'], '', known, false, false), '');
});
