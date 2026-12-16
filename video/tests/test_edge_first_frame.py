"""Synthetic tests for first-frame selection, sink submission and counter attribution."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import edge_first_frame as ff


def fixture():
    events = []

    def emit(name, us, dur=2, pts=None, thread=2, **args):
        if pts is not None:
            args['frame'] = 'format:NV12 timestamp: ' + str(pts) + ' usage: test'
        events.append(dict(pid=11, tid=thread, name=name, ts=us + 900000, dur=dur, args=args))

    emit('hold52-2-play', 0)
    emit(ff.DECODE, 14000, pts=0, thread=1)
    emit(ff.STATE, 14100, type='video', state='BUFFERING_HAVE_ENOUGH')
    emit(ff.START, 14105)
    emit(ff.SELECT, 14300, pts=0)
    emit(ff.SUBMIT, 14400, 7, 0)
    emit(ff.UPDATE, 16000, 80, deadline_min=930000, deadline_max=943333)
    emit(ff.RENDER, 16020, 25, 0)
    emit(ff.STATE, 16300, type='video', state='BUFFERING_HAVE_NOTHING (DECODER_UNDERFLOW)')
    emit(ff.PAUSE, 16303)
    emit(ff.DECODE, 20500, 130, 40000, thread=1)
    emit(ff.DROP, 20560, thread=1, count=1)
    emit(ff.SELECT, 21100, pts=40000)
    emit(ff.STATE, 22300, type='video', state='BUFFERING_HAVE_ENOUGH')
    emit(ff.START, 22310)
    emit(ff.SUBMIT, 30100, 150, 40000)
    emit(ff.SINK, 30170, 9)
    emit('hold52-2-ended', 6020000)
    run = dict(index=2, ended=True, total=150, dropped=1, playMs=15,
               frames=[[31, 0, 1], [48, .04, 2]],
               mediaClock=[[31.1, .003, 31.2, 1, 0, 0], [48.2, .017, 48.4, 6, 1, .04],
                           [6030, 6, 6031, 150, 1, None]])
    return events, run


class TestFirstFrame(unittest.TestCase):
    def test_true_sink_after_underflow(self):
        raw, run = fixture()
        row = ff.measure(ff.extract(raw), run)
        self.assertTrue(row['ordered_underflow'])
        self.assertEqual((row['attempt_pts'], row['sink_pts']), (0, 40000))
        self.assertEqual(row['decode_lead_us'], -4500)
        self.assertEqual(row['quality_media_us'], 17000)
        self.assertTrue(row['notice_in_second_decode'])
        self.assertEqual(row['quality_pts'], 40000)
        self.assertEqual(row['first_update_min_us'], 30000)

    def test_ignore_other_process_and_audio(self):
        raw, run = fixture()
        raw.extend([dict(raw[0], pid=99, name=ff.DROP, args={'count': 4}),
                    dict(raw[8], ts=914305, args={'type': 'audio', 'state': 'BUFFERING_HAVE_NOTHING'})])
        row = ff.measure(ff.extract(raw), run)
        self.assertEqual(row['notices'], 1)
        self.assertEqual(row['underflow_us'], 16300)

    def test_requires_same_thread_and_scope(self):
        raw, run = fixture()
        hit = next(x for x in raw if x['name'] == ff.SINK)
        for field, val in [('tid', 123), ('ts', 930400), ('dur', 110)]:
            changed = [dict(x, **{field: val}) if x is hit else x for x in raw]
            row = ff.measure(ff.extract(changed), run)
            self.assertIsNone(row['sink_pts'])
            self.assertFalse(row['sink_observed'])

    def test_no_dropped_frames(self):
        raw, run = fixture()
        raw = [e for e in raw if e['name'] not in (ff.PAUSE, ff.DROP) and 'NOTHING' not in str(e['args'])]
        run['dropped'] = 0
        for q in run['mediaClock']:
            q[4] = 0
        row = ff.measure(ff.extract(raw), run)
        self.assertFalse(row['ordered_underflow'])
        self.assertIsNone(row['notice_us'])
        self.assertIsNone(row['quality_media_us'])

    def test_ambiguous_or_incomplete(self):
        raw, run = fixture()
        for bad in [raw[:-1], raw+[raw[0]], raw+[next(x for x in raw if x['name']==ff.SUBMIT and x['dur']==150)]]:
            with self.assertRaises(ValueError):
                ff.measure(ff.extract(bad), run)
        with self.assertRaises(ValueError):
            ff.measure(ff.extract(raw), dict(run, dropped=0))

    def test_no_private_frame_labels(self):
        raw, _ = fixture()
        self.assertNotIn('format:NV12', str(ff.extract(raw)))

    def test_count_does_not_imply_underflow(self):
        raw, run = fixture()
        for kind in (ff.PAUSE, ff.UPDATE, ff.STATE, ff.DECODE):
            events = ff.extract([e for e in raw if e['name'] != kind])
            self.assertFalse(ff.measure(events, run)['ordered_underflow'])


if __name__ == '__main__':
    unittest.main()
