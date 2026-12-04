import assert from 'node:assert/strict';
import test from 'node:test';
import { splitTerminalLine } from '../entry/src/main/ets/input/TerminalLine.ts';

const run = (text, foreground = -1) => ({ text, foreground, background: -1, bold: false });

test('keep a colored prompt and wide characters together across style boundaries', () => {
  const runs = [run('目录\n'), run('debian', 0xffbb66), run(':~$ ')];
  assert.deepEqual(splitTerminalLine(runs), {
    history: [run('目录')], line: runs.slice(1), hasHistory: true
  });
});

test('keep blank lines and distinguish an empty editor from an empty screen', () => {
  assert.deepEqual(splitTerminalLine([run('\n\n')]), {
    history: [run('\n')], line: [], hasHistory: true
  });
  const prompt = [run('$ ')];
  assert.deepEqual(splitTerminalLine(prompt), { history: [], line: prompt, hasHistory: false });
});
