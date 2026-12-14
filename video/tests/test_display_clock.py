import csv
import io
import sys
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from display_clock import align, analyze, vblanks

class Clock(unittest.TestCase):
    def test_sample(self):
        def row(v):
            return dict(qpc_frequency=10000000, vblank_qpc=v, hresult="0x00000000")
        self.assertEqual(vblanks([row(120),row(120),row(240)]), [12,24])
        with self.assertRaises(ValueError):
            vblanks([row(240),row(120)])
    def test_exact(self):
        ticks = [(5,10,20), (12,20,30), (37,40,50)]
        self.assertEqual(align(ticks, [20,21,50]), [(5,10,20),(37,40,50)])
        self.assertEqual(align(ticks+[ticks[0]], [20]), [])

    def test_overlap_and_window(self):
        def event(name,t,**args):
            return dict(name=name,ts=t,pid=7,args=args)
        events = [event("hold52-1-play", 1), event("SendBeginFrameDecision", 5),
                  event("ExternalBeginFrameSource::OnBeginFrame", 7000000,
                        begin_frame_args={"frame_time_us":6999980,"interval_delta_us":13333}),
                  event("VideoFrameCompositor::UpdateCurrentFrame",7000050,deadline_min=7013313),
                  event("VideoFrameCompositor::UpdateCurrentFrame",31000000,deadline_min=31000001)]
        for i,k in enumerate(("DRAW_AND_SWAP","BUFFER_SWAP_POST_SUBMIT",
                              "FINISH_BUFFER_SWAP","SWAP_BUFFERS_ACK")):
            events.append(event("Graphics.Pipeline", 7000000+20*i,
                                chrome_graphics_pipeline=dict(step="STEP_"+k,display_trace_id=8)))
        rows = [dict(hresult="0x0",qpc_frequency=1000000,vblank_qpc=t) for t in (1,32000000)]
        ddi = [dict(pid=7,stage="present",start=7000025,end=7000055)]
        out = csv.writer(io.StringIO())
        result = analyze(events,rows,ddi,out)
        self.assertEqual(result["matched"],1)
        self.assertEqual(result["present_overlap"]["p95"],15)
        self.assertEqual(result["draw_ack"]["p95"],60)
        with self.assertRaises(ValueError):
            analyze(events,rows[:1],ddi,out)


if __name__ == "__main__":
    unittest.main()
