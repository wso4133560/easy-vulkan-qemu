import pathlib
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
import venus_placement as cpu


class Placement(unittest.TestCase):
    def test_choose_distinct_cores(self):
        topology = {i: (i//8, i%4) for i in range(16)}
        self.assertEqual(cpu.layout(set(range(16)), {0, 1, 2, 3, 4, 5, 6, 7}, topology, 2),
                         ([1, 2], {0, 3}))
        # Sibling logical processors cannot make up a missing physical core.
        with self.assertRaises(ValueError):
            cpu.layout(set(range(16)), {0, 4, 1, 5, 2, 6}, topology, 2)
        with self.assertRaises(ValueError):
            cpu.layout({0, 1}, set(range(16)), topology, 2)

    def test_affinity_plan(self):
        rows = [(5, 'qemu', True), (6, 'CPU 1/KVM', True),
                (8, 'CPU 0/KVM', True), (10, 'virgl-worker', False)]
        plan = cpu.plan(rows, [3, 6], {2, 4})
        self.assertEqual(plan, {5: {2, 4}, 6: {6}, 8: {3}, 10: {2, 4}})
        with self.assertRaises(ValueError):
            cpu.plan(rows[:-2], [3, 6], {2, 4})
        with self.assertRaises(ValueError):
            cpu.plan(rows, [2, 6], {2, 4})

    def test_partial_failure_restores_prior_state(self):
        current = {1: {1, 2, 3}, 2: {1, 2, 3}}
        def setter(tid, mask):
            if tid == 2:
                raise PermissionError('unavailable')
            current[tid] = set(mask)
        with patch.object(cpu.os, 'sched_getaffinity', side_effect=current.get, create=True), \
             patch.object(cpu.os, 'sched_setaffinity', side_effect=setter, create=True):
            with self.assertRaises(PermissionError):
                cpu.apply({1: {2}, 2: {1}}, set(range(1, 4)))
        self.assertEqual(current[1], {1, 2, 3})


if __name__ == '__main__':
    unittest.main()
