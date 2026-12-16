"""Playback quality and displayed frame coverage are different measurements."""
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools"/"desktop"))
try:
    import numpy as np
except ImportError:
    sys.exit(77)
import playback


class Rates(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name)
        self.page = dict(visibility=[['start', 0, 'visible']], forcePaint=False, paints=[],
                         runs=[dict(index=i, ended=True, width=32, height=20, duration=0.24,
                                    total=6, dropped=2-i) for i in (1, 2)])
        self.groups = []
        self.rows = ['seq,begin_us,sample_us,end_us,detail,frame']
        for start, ids, missing, peak in [(10, [0, 0, 2, 1, -1, 4], [3, 5], 80000),
                                          (40, [1, 2, 3, 4, 5], [0], 40000)]:
            first = len(self.rows)
            for j, frame in enumerate(ids):
                t = (start+j)*40000
                self.rows.append(f'{first+j},{t},{t},{t},{first+j},{frame}')
            self.groups.append(dict(start=start*40000, end=t, seq_start=first,
                                    seq_end=first+len(ids)-1, first=ids[0], last=ids[-1],
                                    unique=6-len(missing), unknown=ids.count(-1), missing=missing,
                                    reversed=[[2, 1]] if 0 in ids else [], max_hold=peak))

    def save(self, viewer=True):
        (self.path/'page.json').write_text(json.dumps(self.page))
        if viewer:
            (self.path/'content.json').write_text(json.dumps(dict(canvas=self.groups)))
            (self.path/'canvas.csv').write_text('\n'.join(self.rows)+'\n')

    def test_counts_use_the_whole_movie_and_keep_unknowns(self):
        self.save()
        a, b = playback.report([self.path], 6)['plays']
        self.assertEqual((a['dropped'], b['dropped']), (1, 0))
        self.assertAlmostEqual(a['drop_pct'], 100/6)
        self.assertEqual((a['canvas'], b['canvas']), (4, 5))
        self.assertAlmostEqual(a['visible_fps'], 4/0.24)
        self.assertEqual((a['unknown'], a['reverse']), (1, 1))
        self.assertEqual(a['p95_ms'], 78)
        self.assertEqual(b['max_ms'], 40)
        self.assertEqual(b['ge80'], 0)

    def test_no_viewer_is_explicit(self):
        self.save(False)
        with self.assertRaises(ValueError):
            playback.report([self.path], 6)
        report = playback.report([self.path], 6, no_viewer=True)
        self.assertNotIn('visible_fps', report['plays'][0])
        self.save()
        with self.assertRaises(ValueError):
            playback.report([self.path], 6, no_viewer=True)

    def test_inconsistent_sequence_and_duplicate_session_fail(self):
        self.save()
        with self.assertRaises(ValueError):
            playback.report([self.path, self.path], 6)
        with self.assertRaises(ValueError):
            playback.report([self.path], 5)
        self.groups[0]['unknown'] = 0
        self.save()
        with self.assertRaises(ValueError):
            playback.report([self.path], 6)
        self.groups[0]['unknown'] = 1
        self.rows.pop(2)
        self.save()
        with self.assertRaises(ValueError):
            playback.report([self.path], 6)

    def clocks(self):
        for play in self.page['runs']:
            n = play['dropped']
            play['mediaClock'] = [[1, 0.018, 1, 2, 0], [4, 0.04, 5, 4, n],
                                  [6, 0.12, 7, 5, n], [8, 0.24, 8, 6, n]]

    def test_quality_windows_count_increments_and_mark_uncertainty(self):
        self.clocks()
        self.page['runs'][0]['dropped'] = 4
        self.page['runs'][0]['mediaClock'] = [
            [0, 0.01, 0, 2, 1], [1, 0.039, 1, 3, 2], [3, 0.04, 4, 5, 3],
            [5, 0.165, 6, 5, 3], [8, 0.24, 8, 6, 4]]
        self.save()
        self.assertNotIn('quality', playback.report([self.path], 6)['plays'][0])
        result = playback.report([self.path], 6, quality_ms=40)
        self.assertEqual(result['quality_ms'], 40)
        a, b = result['plays']
        self.assertEqual(a['quality'], [
            dict(start_ms=0, dropped=2, uncertain=1),
            dict(start_ms=40, dropped=1, uncertain=1),
            dict(start_ms=200, dropped=1, uncertain=1)])
        self.assertEqual(b['quality'], [])
        self.assertEqual(a['canvas'], 4)

    def test_quality_is_optional_and_pooled_by_play(self):
        self.save(False)
        with self.assertRaises(ValueError):
            playback.report([self.path], 6, True, quality_ms=40)
        self.clocks()
        self.save(False)
        sibling = self.path/'next'
        sibling.mkdir()
        (sibling/'page.json').write_text(json.dumps(self.page))
        result = playback.report([self.path, sibling], 6, True, quality_ms=100)
        self.assertEqual(result['plays'][0]['quality'], [
            dict(start_ms=0, dropped=2, uncertain=0)])
        self.assertEqual(result['plays'][1]['quality'], [])

    def test_counter_jump_at_exact_decimal_boundary_and_movie_end(self):
        r = dict(total=50, dropped=3, duration=2.002, mediaClock=[
            [1, 0.999, 1, 20, 0], [2, 1.001, 2, 23, 2], [3, 2.002, 3, 50, 3]])
        slots = {}
        playback.collect_quality(r, 1001, slots)
        self.assertEqual(slots, {1001: dict(start_ms=1001, dropped=3, uncertain=2)})

    def test_damaged_clock_cannot_imply_zero_loss(self):
        self.clocks()
        self.save(False)
        for width in (0, -1, True, 0.5):
            with self.subTest(width=width), self.assertRaises(ValueError):
                playback.report([self.path], 6, True, quality_ms=width)
        for i, j, value in [(0, 1, -1), (0, 0, 5), (1, 2, 0), (1, 1, 0),
                           (1, 1, float('nan')), (2, 4, 0), (2, 3, 2), (2, 3, 8),
                           (2, 4, 1.5), (2, 4, True), (3, 1, 1), (3, 4, 2),
                           (3, 3, 5)]:
            self.clocks()
            self.page['runs'][0]['mediaClock'][i][j] = value
            self.save(False)
            with self.subTest(i=i, j=j, v=value), self.assertRaises(ValueError):
                playback.report([self.path], 6, True, quality_ms=40)

    def test_invalid_page_is_not_silently_averaged(self):
        for name, value in [('ended', False), ('duration', 0), ('dropped', -1),
                            ('dropped', 7), ('index', 2), ('width', 0)]:
            r = self.page['runs'][0]
            saved, r[name] = r[name], value
            self.save()
            with self.subTest(name=name), self.assertRaises(ValueError):
                playback.report([self.path], 6)
            r[name] = saved
        self.page['visibility'].append(['end', 100, 'hidden'])
        self.save()
        with self.assertRaises(ValueError):
            playback.report([self.path], 6)


if __name__ == '__main__':
    unittest.main()
