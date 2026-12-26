# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Synthetic trace fixtures only. No compiler, linker or test executable runs."""

from itertools import accumulate, product
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import trace_check as trace


def events(ice=(3100, 4200), overflow=(4400, 5600)):
    # TimeProfiler.cpp projects the two endpoints separately.
    def event(name, start, end, **args):
        return dict(name=name, pid=7, tid=80, ph='X',
                    ts=start // 1000, dur=end // 1000 - start // 1000, args=args)
    return [
        event('isIntegerConstantExpr', *ice, detail='<test.c:3:18>'),
        event('EvaluateKnownConstIntCheckOverflow', *overflow, detail='<test.c:3:18>'),
        event('ParseDeclarationOrFunctionDefinition', 2300, 6400, detail='test.c:2:1'),
        event('PerformPendingInstantiations', 6700, 7100),
        event('Frontend', 1500, 8300, file='test.c'),
        event('ExecuteCompiler', 1100, 9800),
    ]


def inspect(records):
    return trace.close_order({'traceEvents': records}, Path('/isolated/test.c'))


class TraceTest(unittest.TestCase):
    def test_endpoint_quantization(self):
        # Every pair is disjoint and strictly ordered at nanosecond precision.
        for first, second, expected in (
                ((3200, 4300), (4400, 5500), 'siblings'),
                ((3200, 3400), (3500, 5500), 'ice_inside_overflow'),
                ((3200, 3400), (3500, 3600), 'ice_inside_overflow'),
                ((3200, 4400), (4500, 4600), 'overflow_inside_ice')):
            self.assertLess(first[1], second[0])
            spans, others = inspect(events(first, second))
            self.assertFalse(others)
            self.assertEqual(trace.indentation(spans), expected)

    def test_non_strict_bounds(self):
        # All contact patterns in the six-event projection, including
        # collapse of parent boundaries, must remain legal.
        for deltas in product((0, 1), repeat=11):
            times = list(accumulate(deltas, initial=1))
            records = events()
            for record, (start, end) in zip(records, ((3, 4), (5, 6), (2, 7),
                                                     (8, 9), (1, 10), (0, 11))):
                record.update(ts=times[start], dur=times[end] - times[start])
            spans, _ = inspect(records)
            self.assertIn(trace.indentation(spans),
                          ('siblings', 'ice_inside_overflow', 'overflow_inside_ice', 'enclosing_tie'))

    def test_scope_integrity(self):
        valid = events()
        for bad in (valid[:-1], valid[1:], valid + [valid[0]],
                    [valid[1], valid[0], *valid[2:]], valid[::-1]):
            with self.assertRaisesRegex(RuntimeError, 'scope list'):
                inspect(bad)
        for index, change in (
                (0, dict(name='renamed')),
                (0, dict(ph='i')),
                (0, dict(args={'detail': '<test.c:3:19>'})),
                (1, dict(tid=81)),
                (1, dict(pid=8)),
                (2, dict(args={'detail': 'wrong.c:2:1'})),
                (4, dict(args={'file': '/wrong/test.c'})),
                (5, dict(args={'detail': 'unexpected'}))):
            records = events()
            records[index].update(change)
            with self.assertRaises(RuntimeError):
                inspect(records)

    def test_complete_span_at_zero_and_summaries(self):
        records = events()
        records[5].update(ts=0, dur=9)
        records += [dict(name='Total Frontend', ph='X', ts=0),
                    dict(name='thread_name', ph='M', ts=0),
                    dict(name='Source', ph='b', ts=1),
                    dict(name='outside', ph='X', ts=0)]
        spans, other = inspect(records)
        self.assertEqual(trace.indentation(spans), 'zero_start_dropped')
        self.assertEqual(other, ('outside',))

    def test_reject_impossible_intervals(self):
        for index, change in ((0, dict(dur=-1)), (1, dict(ts=True)), (1, dict(ts=3)),
                              (2, dict(ts=4)), (2, dict(dur=5)), (3, dict(ts=5)),
                              (4, dict(dur=4)), (5, dict(ts=2)), (5, dict(dur=2**63-1))):
            records = events()
            records[index].update(change)
            with self.assertRaises(RuntimeError):
                inspect(records)

    def test_interleaved_staging(self):
        with tempfile.TemporaryDirectory() as temp:
            top = Path(temp).resolve()
            control, candidate = [top / side / 'bin/clang-23' for side in ('A', 'B')]
            paths = []
            for name, target in ((b'A', control), (b'B', candidate)):
                target.parent.mkdir(parents=True)
                target.write_bytes(name)
                target.chmod(0o700)
                for alias in ('clang', 'clang++', 'clang-cl', 'clang-cpp'):
                    target.with_name(alias).symlink_to('clang-23')
                resources = target.parents[1] / 'lib/clang/23/include'
                resources.mkdir(parents=True)
                (resources / 'stddef.h').write_bytes(b'test')
            drivers = trace.driver_pair(control, candidate)

            def simulate(command, cwd, **ignored):
                paths.append(command[0].read_bytes())
                self.assertEqual((cwd / 'test.c').read_bytes(), trace.SOURCE)
                (cwd / 'trace.json').write_text(json.dumps(dict(traceEvents=events())))
                return subprocess.CompletedProcess(command, 0)

            for blocks in (1, 2):
                paths.clear()
                root = top / str(blocks)
                root.mkdir()
                with patch.object(trace.subprocess, 'run', side_effect=simulate):
                    result = trace.check(root, drivers, blocks)
                self.assertEqual(result['invocations'], 4 * blocks)
                self.assertEqual(b''.join(paths), b'ABBABAAB'[:4*blocks])
                self.assertNotIn(str(top), json.dumps(result))
                self.assertEqual(len(list((root / 'private').glob('*.json'))), 4 * blocks)


if __name__ == '__main__':
    unittest.main()
