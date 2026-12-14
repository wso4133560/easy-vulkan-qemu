"""Check both sides of a cross-process timing capture using synthetic QPCs."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import window_clock as wc
import window_export as we


def raw(n):
    # Guest frequency is 20 MHz. A clock origin other than zero must work.
    t = 200_000 + 10_000 * n
    q = 20 * (100_000 + n * 1000)
    return dict(p=10_000, tid=3, seq=n, mode=2, grid=t, target=t, now=t+400,
                next=t+10_000, callback=q+300, wake=q+540, clock=q+800,
                notify=q+1000, returned=q+1400, event_qpc=q+1800)


def frame(n, delay=0):
    f = 100_070 + n * 1000 + delay
    return dict(kind='frame', ts=f+40, frame=f, interval=1000)


def choice(f, pts):
    return dict(frame_at=f['ts'], lo=f['frame']+1000, tid=7,
                at=f['ts']+45, pts=pts)


def export(hit=False, pending=True):
    def e(kind, start, end, **kw):
        r = dict(kind=kind, pid=4, thread=1, start=start, end=end, us=end-start,
                 info=320, aux=180, session=1, seq=14, view=0)
        r.update(kw)
        return r
    rows = [e(50, 100, 200), e(51, 210, 240), e(52, 245, 295),
            e(141, 250, 260, info=int(pending))]
    if pending:
        rows.append(e(142, 262, 288))
    for i in range(5):
        rows.append(e(134+i, 102+10*i, 111+10*i))
    if hit:
        rows.extend([e(143, 10, 90, seq=7, thread=2), e(144, 156, 159, view=7)])
    else:
        rows.extend([e(139, 156, 196), e(140, 165, 180)])
    return rows


class TestClock(unittest.TestCase):
    def test_compose(self):
        ticks = wc.convert([raw(n) for n in range(4)], 20_000_000)
        self.assertEqual([ticks[0][k] for k in ('target', 'timer', 'wake', 'flip')],
                         [100_000, 15, 12, 23])
        viz = [frame(0), frame(3, 19)]
        calls = [choice(f, n*3000) for n, f in enumerate(viz)]
        play = dict(index=1, choices=calls, jumps=[dict(confirmed=True, choices=calls)])
        a, b = wc.correlate(ticks, viz, [play])
        self.assertEqual((a['sample'], b['delta_lo'], b['step']), (20, 3019, 3))
        self.assertTrue(b['confirmed'])
        self.assertEqual(b['delta_sample'], 19)

    def test_invalid_clock(self):
        for bad in (dict(seq=3), dict(wake=1), dict(target=210001), dict(tid=2),
                    dict(mode=0), dict(event_qpc=100)):
            with self.assertRaises(ValueError):
                wc.convert([raw(0), dict(raw(1), **bad)], 20_000_000)

    def test_ambiguous_and_stale(self):
        ticks = wc.convert([raw(0), raw(1)], 20_000_000)
        for viz in ([frame(0)]*2, [frame(0), frame(0, 25)], [frame(0, 550)],
                    [frame(0, -90)], [dict(frame(0), interval=1100)]):
            play = dict(index=1, choices=[choice(viz[0], 0)], jumps=[])
            self.assertFalse(wc.correlate(ticks, viz, [play])[0]['matched'])


class TestExport(unittest.TestCase):
    def test_splits(self):
        r, = we.collect(export())
        self.assertEqual((r['window_export_us'], r['export_layout_us'],
                          r['export_layout_call_us'], r['resident_paging_us']), (100, 40, 15, 26))
        r, = we.collect(export(True, False))
        self.assertEqual((r['hit'], r['prefetch_us'], r['resident_paging_us'],
                          r['export_layout_call_us']), (True, 80, 0, 0))

    def test_rejected(self):
        for kind, changes in [(143, dict(pid=5)), (143, dict(end=110)), (144, dict(view=8)),
                              (137, dict(thread=3)), (141, dict(info=0)), (136, dict(start=100)),
                              (135, dict(session=0)), (51, dict(info=640))]:
            rows = export(True)
            next(e for e in rows if e['kind'] == kind).update(changes)
            with self.assertRaises(ValueError):
                we.collect(rows)
        with self.assertRaises(ValueError):
            we.collect(export(False)[:-1])
        with self.assertRaises(ValueError):
            we.collect(export(True) + [dict(e, seq=19) for e in export(True) if e['kind'] != 143])


if __name__ == '__main__':
    unittest.main()
