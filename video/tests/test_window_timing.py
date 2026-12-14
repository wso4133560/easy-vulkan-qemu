"""Non-interactive WDDM callback and native visual acceptance checks."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from window_timing import analyze, summarize
from window_visual import classify, colour, inspect


def capture(model=2):
    driver, etw = [], []

    def mark(kind, a, b, info=0, aux=1, thread=4):
        driver.append(dict(kind=kind, start=a, end=b, thread=thread, pid=10,
                           session=2, seq=1, view=1, info=info, aux=aux))

    def event(kind, t, pid=10, value=0, token=0):
        etw.append(dict(kind=kind, us=t, pid=pid, tid=4, token=token, value=value,
                        surface=123, count=3, bind=12))

    mark(97, 2, 3, 768, 576)
    mark(100, 1, 2, 11, 0)
    mark(115, 1, 9)
    mark(92, 10, 32)
    mark(105, 30, 31)
    mark(113, 33, 34)
    mark(116, 11, 12, 48, 0)
    mark(121, 6, 7, 1 | (1 << 16), 321 | (181 << 16))
    mark(122, 13, 19, 5, 1)
    mark(123, 47, 50, 5, 1, 5)
    mark(117, 50, 52, 48, 0, 5)
    event('schedule', 1, 20)
    if model == 2:
        event('dxgi-start', 1)
        event('surface', 19)
        event('dxgi-stop', 35)
        event('state', 60, 20, 3)
        event('update', 61, 20)
    event('history', 20, value=model, token=99)
    event('present', 22)
    event('history-info', 54, 4, token=99)
    event('get-history', 59, 20)
    return driver, etw


class WindowTiming(unittest.TestCase):
    def test_flip(self):
        rows = analyze(*capture())
        r = rows[0]
        self.assertEqual((r['in_frame'], r['update'], r['left'], r['bottom']), (40, 41, 1, 181))
        group = summarize(rows)['2/48']
        self.assertEqual(group['dxgi_stop']['before_write'], 1)
        self.assertEqual(group['in_frame']['before_signal'], 0)

    def test_no_fake_composition_binding(self):
        q = analyze(*capture(7))[0]
        self.assertEqual(q['next_poll'], 39)
        self.assertIsNone(q['in_frame'])
        self.assertIsNone(q['dxgi_stop'])

    def test_token_lifetime(self):
        driver, etw = capture()
        def reuse(start):
            return [dict(etw[-4], us=start), dict(etw[-2], us=start+2)]
        self.assertEqual(analyze(driver, etw+reuse(80))[0]['info'], 34)
        with self.assertRaises(ValueError):
            analyze(driver, etw+reuse(25))

    def test_missing_or_corrupt(self):
        for k, diff in [(117, dict(start=49)), (117, dict(thread=44)), (116, dict(thread=5)),
                        (123, dict(aux=0)), (123, dict(view=2)), (121, dict(aux=999999)),
                        (92, dict(aux=0)), (122, dict(info=6)), (122, dict(aux=0))]:
            with self.subTest(kind=k, diff=diff), self.assertRaises(ValueError):
                d, events = capture()
                next(r for r in d if r['kind']==k).update(diff)
                analyze(d, events)
        d, events = capture()
        for bad in (d[:-1], d+d[:1]):
            with self.assertRaises(ValueError):
                analyze(bad, events)
        with self.assertRaises(ValueError):
            analyze(d, events+[events[2]])

    def test_marker_and_adjacent_window(self):
        for c, label in [(0xff00ff, 'marker'), (colour(0, 1), 'previous'),
                         (colour(1, 1), 'other_window'), (colour(0, 2), 'current')]:
            row = dict.fromkeys(('tl','tr','centre','bl','br'), c)
            row['expected'] = colour(0, 2)
            self.assertEqual(classify(row, 0, 2, 1), label)
            row['br'] = 0xff00ff
            self.assertIn('marker', classify(row, 0, 2, 1))

    def test_wrong_lease_or_capture(self):
        q = analyze(*capture())[0]
        with self.assertRaises(ValueError):
            inspect([], [q], 2)
        z = []
        for i in range(12):
            w, j, phase = i%2, i//6, i//2%3+1
            pixel = colour(w, 1-int(w>j))
            r = dict.fromkeys(('tl','tr','centre','bl','br','expected'), pixel)
            t = 40+20*(i//2)
            z.append(dict(r, frame=1, updated=j, window=w, begin=10, stop=35, commit=36,
                          first=t, last=t+1, **{'pass':phase}))
        self.assertEqual(inspect(z, [q]*4, 2, steps=1)['points'], 60)
        z[3]['first'] += 1
        with self.assertRaises(ValueError):
            inspect(z, [q]*4, 2, steps=1)


if __name__ == '__main__':
    unittest.main()
