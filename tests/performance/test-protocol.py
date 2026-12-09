#!/usr/bin/env python3
"""Check measurement validation with explicit protocol fixtures, never benchmarks."""
import importlib.util
import json
import os
from pathlib import Path
import sys
import tempfile
import time
import unittest

spec = importlib.util.spec_from_file_location('comparison', Path(__file__).with_name('compare-backends.py'))
comparison = importlib.util.module_from_spec(spec)
spec.loader.exec_module(comparison)


class Protocol(unittest.TestCase):
    def run_fixture(self, frames, expected='out', code=7):
        with tempfile.TemporaryDirectory() as directory:
            script = Path(directory) / 'fixture.py'
            script.write_text('import sys\nfor _ in range(2): sys.stdin.readline()\n' +
                              '\n'.join(f'print({("DSHG1 " + json.dumps(frame))!r}, flush=True)' for frame in frames))
            guest = comparison.Guest([sys.executable, str(script)], os.environ.copy(), Path(directory) / 'log')
            try:
                return guest.command(['fixture'], expected, code, timeout=2)
            finally:
                guest.dispose()

    def frames(self):
        payload = [('started', {}), ('data', dict(stream='stdout', offset='0', data='b3V0')),
                   ('eof', dict(stream='stdout', through='3')), ('eof', dict(stream='stderr', through='0')),
                   ('complete', dict(exitCode=7))]
        return [dict(v=1, epoch=comparison.EPOCH, job=1, seq=i+1, kind=kind, **fields)
                for i, (kind, fields) in enumerate(payload)]

    def test_expected_nonzero_exit(self):
        result = self.run_fixture(self.frames())
        self.assertEqual(result['exit_code'], 7)
        self.assertEqual(result['stdout'], 'out')

    def test_missing_eof_rejected(self):
        frames = self.frames()
        del frames[3]
        frames[-1]['seq'] = 4
        with self.assertRaises(AssertionError):
            self.run_fixture(frames)

    def test_wrong_exit_rejected(self):
        with self.assertRaises(AssertionError):
            self.run_fixture(self.frames(), code=0)

    def test_wrong_output_rejected(self):
        with self.assertRaises(AssertionError):
            self.run_fixture(self.frames(), expected='different')

    def test_offset_gap_rejected(self):
        frames = self.frames()
        frames[1]['offset'] = '1'
        with self.assertRaises(AssertionError):
            self.run_fixture(frames)

    def test_sequence_gap_rejected(self):
        frames = self.frames()
        frames[0]['seq'] = 2
        with self.assertRaises(AssertionError):
            self.run_fixture(frames)

    def test_console_closed_rejected(self):
        with self.assertRaises(RuntimeError):
            self.run_fixture(self.frames()[:1])


if __name__ == '__main__':
    unittest.main()
