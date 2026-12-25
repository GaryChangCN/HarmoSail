// SPDX-License-Identifier: GPL-2.0-only
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
import { runInNewContext } from 'node:vm';
import test from 'node:test';
import { appendBootLog, crashExcerpt, diagnosticText } from '../entry/src/main/ets/input/DiagnosticText.ts';
import { installList, optionalTools } from '../entry/src/main/ets/input/OptionalTools.ts';
import { collapseHome, homeFrames, insertHomePage, selectionState, toggleSelection } from '../entry/src/main/ets/storage/HomeTree.ts';

test('selection inherits by path component, keeps partial branches, and coalesces overrides', () => {
  let rules = toggleSelection([], 'work/abc');
  assert.equal(selectionState(rules, 'work'), 'partial');
  assert.equal(selectionState(rules, 'work/abc/code'), 'checked');
  assert.equal(selectionState(rules, 'work/abcd'), 'empty');
  assert.equal(selectionState(rules, 'work2'), 'empty');
  rules = toggleSelection(rules, 'work/abc/logs');
  assert.equal(selectionState(rules, 'work/abc'), 'partial');
  assert.equal(selectionState(rules, 'work/abc/logs/debug'), 'empty');
  rules = toggleSelection(rules, 'work/abc/logs/debug');
  assert.equal(selectionState(rules, 'work/abc/logs/debug'), 'checked');
  assert.equal(selectionState(rules, 'work/abc/logs/other'), 'empty');
  rules = toggleSelection(rules, 'work');
  assert.deepEqual(rules, [{ path: 'work', checked: true }]);
  assert.deepEqual(toggleSelection(rules, 'work'), []);
});

test('pages insert below a directory; collapse removes only its descendants', () => {
  const entry = (name, directory = false) => ({ name, directory, size: 3 });
  let rows = insertHomePage([], -1, '', [entry('a', true), entry('ab')], '');
  rows = insertHomePage(rows, 0, 'a', [entry('中文', true)], '中文');
  assert.equal(rows[2].title, '加载更多');
  rows = insertHomePage(rows, 2, 'a', [entry('文件')], '');
  rows = insertHomePage(rows, 1, 'a/中文', [], '');
  assert.equal(rows[2].title, '没有可显示的文件');
  assert.equal(rows[3].path, 'a/文件');
  assert.equal(rows[4].path, 'ab');
  assert.deepEqual(collapseHome(rows, 0).map(row => row.path), ['a', 'ab']);
});

test('Unicode selection requests fit atomic serial writes and oversize requests send nothing', () => {
  const request = { action: 'start', token: 1, hidden: true,
    rules: Array.from({ length: 170 }, (_, i) => ({ path: '中文/📦 ' + i, checked: true })) };
  const frames = homeFrames(request);
  assert.ok(frames.length > 1 && frames.every(frame => Buffer.byteLength(frame) <= 4096));
  assert.deepEqual(JSON.parse(frames.join('')), { op: 'home', ...request });
  assert.deepEqual(homeFrames({ ...request, path: '汉'.repeat(20000) }), []);
});

test('tool list matches guest allowlist, ignores duplicates, installed tools and free-form input', () => {
  const agent = readFileSync(new URL('../native/terminal/optional_tools.py', import.meta.url), 'utf8');
  const packages = Array.from(agent.match(/PACKAGES = \(([^)]+)\)/s)[1].matchAll(/'([^']+)'/g), m => m[1]);
  assert.deepEqual(optionalTools.map(t => t.name).sort(), packages.sort());
  assert.deepEqual(installList(['tree', 'apt', 'tree', 'vim', '--help'], ['vim']), ['tree']);
  assert.deepEqual(installList([], []), []);
});

test('diagnostics separate logs from summary and bound retained text and crash frames', () => {
  const crash = crashExcerpt('reason\nother', 'unrelated\n' + Array.from({length: 15}, (_, i) => '#' + i + ' pc').join('\n'), 0);
  assert.equal(crash.split('\n').length, 14);
  assert.doesNotMatch(crash, /unrelated|other|#12/);
  assert.match(diagnosticText('version', 'running', 2, crash), /version.*\n.*running.*\n.*2/);
  assert.doesNotMatch(diagnosticText('version', 'running', 2, crash), /启动日志/);
  const log = appendBootLog('old'.repeat(200000), 'record');
  assert.ok(log.endsWith('record') && log.startsWith('[启动日志过长'));
  assert.ok(log.length <= 512 * 1024 + 40);
  assert.equal(appendBootLog(log, 'next').split('启动日志过长').length, 2);
  assert.ok(diagnosticText('version', 'running', 2, crash, log).endsWith(log));
});

const readEts = path => readFileSync(new URL('../entry/src/main/ets/' + path + '.ets', import.meta.url), 'utf8');
function runEts(source, api, services) {
  const executable = stripTypeScriptTypes(source.replace(/^import .*;\n/gm, '').replace(/^export /gm, ''));
  return runInNewContext(executable + '\n(' + api + ')', services);
}

test('copy uses a local-only pasteboard and never needs a pasteboard read', async () => {
  const source = readEts('components/DiagnosticPanel').split('@Component')[0];
  let copied;
  const pasteboard = {
    MIMETYPE_TEXT_PLAIN: 'text/plain', ShareOption: { LOCALDEVICE: 2 },
    createData: (type, value) => ({ type, value, getProperty: () => ({}), setProperty(p) { this.properties = p; } }),
    getSystemPasteboard: () => ({ setData: async data => { copied = data; } })
  };
  const copy = runEts(source, 'copyLocalText', { pasteboard });
  await copy('synthetic diagnostic');
  assert.equal(copied.type, 'text/plain');
  assert.equal(copied.value, 'synthetic diagnostic');
  assert.equal(copied.properties.shareOption, 2);
});

function receiveFixture(options = {}) {
  const local = [], saved = [], messages = [], requests = [];
  let opened = 0, deleted = 0, picked = 0;
  const digest = data => createHash('sha256').update(Buffer.from(data)).digest('hex');
  const fileIo = {
    OpenMode: { CREATE: 1, WRITE_ONLY: 2 },
    openSync: () => ({ fd: 1 }), closeSync: () => {},
    unlinkSync: () => { deleted++; },
    write: async (fd, data) => {
      if (options.failWrite) throw Error('full');
      if (options.wait) await options.wait;
      const bytes = Buffer.from(data).subarray(0, options.maxWrite);
      local.push(...bytes);
      return bytes.length;
    },
    open: async () => { opened++; return { fd: 2 }; },
    close: async () => {}, fsync: async () => {},
    stat: async () => ({ size: options.existing || saved.length }),
    truncate: async () => { saved.length = 0; },
    copyFile: async () => {
      saved.push(...local.slice(0, options.short ? 1 : undefined));
    }
  };
  const util = {
    generateRandomUUID: () => '00000000-0000-0000-0000-000000000000',
    Base64Helper: class { decodeSync(data) { return Uint8Array.from(Buffer.from(data, 'base64')); } }
  };
  const Archive = runEts(readEts('storage/HomeArchive'), 'HomeArchive', {
    fileIo, hash: { hash: async () => digest(local) }, util, setTimeout, clearTimeout,
    statfs: { getFreeSizeSync: () => options.noSpace ? 0 : 5e9 }
  });
  const receiver = new Archive('/cache', 7, req => { requests.push(req); return true; },
    async () => { picked++; return options.dismiss ? '' : 'file://synthetic.zip'; },
    (msg, done) => messages.push({ msg, done }));
  receiver.start([{ path: 'sample', checked: true }], false);
  const data = (offset, text, token = 7) => receiver.receive({ action: 'data', token, offset,
    data: Buffer.from(text).toString('base64') });
  const done = text => receiver.receive({ action: 'done', token: 7, offset: Buffer.byteLength(text), digest: digest(text) });
  const check = async () => {
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(messages.filter(m => m.done).length, 1);
    assert.equal(deleted, 1);
    return { opened, picked, message: messages.at(-1).msg, saved: Buffer.from(saved).toString() };
  };
  return { receiver, data, done, check, requests };
}

test('ZIP receiver orders partial writes, checks SHA-256 and ignores stale frames', async () => {
  const f = receiveFixture({ maxWrite: 2 });
  f.data(0, 'stale', 6);
  f.data(0, 'first');
  f.data(5, '中文');
  f.done('first中文');
  const result = await f.check();
  assert.equal(result.saved, 'first中文');
  assert.match(result.message, /已保存/);
});

test('an aborted or corrupt ZIP never reaches the picker', async () => {
  for (const mode of ['gap', 'digest', 'failed', 'noSpace', 'failWrite', 'short-data']) {
    const f = receiveFixture({ [mode]: true });
    f.data(mode === 'gap' ? 1 : 0, 'abc');
    if (mode === 'failed') f.receiver.receive({ token: 7, action: 'failed' });
    else f.done(mode === 'digest' ? 'xyz' : mode === 'short-data' ? 'abcde' : 'abc');
    const result = await f.check();
    assert.equal(result.picked, 0);
    assert.equal(result.saved, '');
  }
});

test('cancellation while writing defers cleanup and rejects late data', async () => {
  let resume;
  const wait = new Promise(resolve => { resume = resolve; });
  const f = receiveFixture({ wait });
  f.data(0, 'abc');
  f.receiver.cancel();
  f.done('abc');
  resume();
  const result = await f.check();
  assert.equal(result.picked, 0);
  assert.equal(f.requests.at(-1).action, 'cancel');
});

test('cancelling save, existing files and short copies are not reported as success', async () => {
  for (const options of [{ dismiss: true }, { existing: 12 }, { short: true }]) {
    const f = receiveFixture(options);
    f.data(0, 'abc');
    f.done('abc');
    const result = await f.check();
    assert.equal(result.saved, '');
    assert.doesNotMatch(result.message, /已保存/);
  }
});
