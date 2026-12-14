import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
from edge_selection import paired, windows, extract, blockers, readbacks, READ, ENTITY, ARGB


def evt(name, ts, pts=None, **kw):
    return dict(name=name, ts=ts, pts=pts, pid=11, tid=7, us=30, **kw)


def timeline():
    return [evt('MojoVideoDecoder::OnVideoFrameDecoded', 20, 40000),
            evt('MojoVideoDecoder::OnVideoFrameDecoded', 30, 80000),
            evt('VideoFrameCompositor::UpdateCurrentFrame', 99990, lo=110000, hi=150000),
            evt('VideoFrameCompositor::SetCurrentFrame', 100000, 0),
            evt('VideoFrameCompositor::UpdateCurrentFrame', 139990, lo=150000, hi=190000),
            evt('VideoRendererImpl::Render', 139995, 120000),
            evt('VideoFrameCompositor::SetCurrentFrame', 140000, 120000),
            evt('VideoFramesDropped', 140080, count=2)]


class Selection(unittest.TestCase):
    def test_catch_up_inside_normal_interval(self):
        item, = paired(timeline(), 11)
        self.assertTrue(item['confirmed'])
        self.assertTrue(item['ready_before_previous'])
        self.assertEqual(item['deadline_step_us'], 40000)
        self.assertEqual(item['selected_gap_us'], 40000)
        self.assertEqual(item['decoded_leads_us'], [99980, 99970])

    def test_wrong_pid_and_wrong_count_are_not_evidence(self):
        data = timeline()
        data[0]['pid'] = 99
        data[-1]['count'] = 1
        data.append(dict(data[-1], pid=22, count=2))
        item, = paired(data, 11)
        self.assertFalse(item['confirmed'])
        self.assertFalse(item['ready_before_previous'])

    def test_prior_render_or_missing_pair_disqualifies(self):
        data = timeline()
        data.insert(4, evt('VideoRendererImpl::Render', 111000, 40000))
        self.assertFalse(paired(data, 11)[0]['confirmed'])
        data[3]['pts'] = 40000
        self.assertFalse(paired(data, 11))

    def test_clip_map_to_present_and_do_not_double_count(self):
        def row(stage, a, b, w=960, h=540, pid=3):
            return dict(stage=stage, pid=pid, start=a, end=b, thread=5, info=w, aux=h)
        rows = [row('present', 0, 150), row('blt-wait', 30, 140),
                row('blt-wait', 70, 140, pid=42), row('blt-wait', 120, 180),
                row('present', 151, 190), row('blt-wait', 160, 180, 1024, 736)]
        result = windows(rows, 3, 50, 170)
        self.assertEqual(result['960x540']['map_us'], 90)
        self.assertEqual(result['1024x736']['map_us'], 10)
        self.assertEqual(result['960x540']['present_us'], 100)
        self.assertEqual(result['1024x736']['present_us'], 19)

    def test_nested_page_read_and_other_process_noise(self):
        data = timeline() + [dict(evt(ENTITY, 94000), us=50000),
                             dict(evt(READ, 98000), us=41000),
                             dict(evt(ARGB, 110000), pid=33, us=27000, cpu_us=876),
                             dict(evt(ARGB, 90000), pid=58, us=50000)]
        item, = blockers(data, 11, 33, 20)
        tasks = item['tasks']
        self.assertTrue(tasks[READ]['in_page_handler'])
        self.assertEqual(tasks[READ]['overlap_us'], 39000)
        self.assertEqual(tasks[ARGB]['cpu_us'], 876)
        self.assertEqual(tasks[ARGB]['overlap_us'], 27000)
        self.assertNotIn('window_map_us', tasks[ARGB])
        data[-4]['tid'] = 99
        self.assertFalse(blockers(data, 11, 33, 20)[0]['tasks'][READ]['in_page_handler'])

    def test_readback_without_drop_and_ambiguous_gpu_intervals(self):
        data = [dict(evt(ENTITY, 1000), us=18000), dict(evt(READ, 1400), us=14000),
                dict(evt(ARGB, 5000), pid=33, us=8000, gpu_main=True)]
        row, = readbacks(data, 11, 33, 100)
        self.assertEqual(row['gpu_start_us'], 4900)
        self.assertTrue(row['in_page_handler'] and row['gpu_main'])
        self.assertNotIn("overlap", row)
        ambiguous, = readbacks(data + [data[-1]], 11, 33, 100)
        self.assertEqual(ambiguous['gpu_intervals'], 2)
        self.assertNotIn("gpu_us", ambiguous)

    def test_filter_only_known_mojo_labels(self):
        args = {'chrome_mojo_event_info': {'watcher_notify_interface_tag': ENTITY},
                'deadline_max': 'unknown', 'count': 'other'}
        event = dict(name='SimpleWatcher::OnHandleReady', ts=20, pid=11, tid=7, args=args)
        tagged, = extract([event])
        self.assertEqual(tagged['name'], ENTITY)
        self.assertIsNone(tagged['hi'])
        self.assertIsNone(tagged['count'])
        args['chrome_mojo_event_info']['watcher_notify_interface_tag'] = 'unknown'
        self.assertFalse(extract([event]))

    def test_extract_keeps_only_numeric_fields(self):
        e = dict(name='VideoRendererImpl::Render', ts=1, tid=2, pid=3,
                 args={'frame': 'timestamp:80000 other', 'url': 'ignored'})
        r, = extract([e, dict(e, name='unrelated')])
        self.assertEqual(r['pts'], 80000)
        self.assertNotIn('args', r)


if __name__ == '__main__':
    unittest.main()
