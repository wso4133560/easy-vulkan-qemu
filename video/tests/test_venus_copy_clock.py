"""Offline cross-clock bounds, rejection and attribution tests."""
from pathlib import Path
import sys
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
import venus_copy_clock as c


class Clock(unittest.TestCase):
    def test_intersection_accepts_drift_but_rejects_misalignment(self):
        # A 20 ppm clock can shift 4 microseconds across this window.
        a = [(q, q*1000+50000-(q-500000)//50, q*1000+50800-(q-500000)//50)
             for q in range(400000,610000,10000)]
        offset, radius, n = c.bracket(a, 500000)
        self.assertLessEqual(abs(offset-50000),radius)
        self.assertEqual(n, 21)
        self.assertLess(radius, 3000)
        with self.assertRaises(ValueError):
            c.bracket(a+[(500000,500400000,500401000)],500000)
        with self.assertRaises(ValueError):
            c.bracket(a[:1],500000)

    def test_subtraction_before_conversion_preserves_small_gpu_deltas(self):
        # Absolute device timestamps may exceed exact double precision.
        base=1797189382535091936
        top,prev,done=c.calibrate(dict(top=base,prev=base+33,done=base+111,
            gpu=base+10000,cpu=8000000,period=0.5,error=21))
        self.assertEqual((top,prev,done),(7995000,7995016,7995056))
        with self.assertRaises(ValueError):
            c.calibrate(dict(top=9,prev=5,done=15,gpu=22,cpu=100,period=1,error=2))

    def test_no_double_counting_on_worker_threads(self):
        self.assertEqual(c.overlap([(0,40),(10,45),(30,60),(55,70),(90,120)],20,100),60)
        self.assertEqual(c.overlap([],0,200),0)

    def test_library_attribution_is_nested_clipped_and_thread_local(self):
        rows = [dict(stage=stage,thread=tid,start=a,end=b) for stage,tid,a,b in (
            ("cs-vs",1,1,110), ("cs-library-lock",1,2,108),
            ("cs-fs",1,112,145), ("cs-library-lock",1,112,144),
            ("cs-library-lock",2,112,144), ("cs-fs",2,180,210),
            ("cs-library-lock",1,181,193))]
        self.assertEqual(c.library_waits(rows,1,8,190),
                         dict(vs_lock_us=100,fs_lock_us=32,unknown_lock_us=9))
        rows.append(dict(stage="cs-vs",thread=1,start=1,end=155))
        self.assertEqual(c.library_waits(rows,1,8,190)["unknown_lock_us"],141)

    def test_total_and_worker_identity_with_snapshot(self):
        # Event records are published in completion order. Imported DXVK
        # spans can be older and must not contribute a false clock anchor.
        vt=c.vt
        trace=[(900+i,901+i,12,7,1,0,1,0,0,0) for i in range(12)]
        trace += [(997,999,37,7,1,0,5,8,32,32),
                  (1000,2200,42,7,2,0,5,8,32,32),
                  (1010,1180,57,7,2,0,5,8,32,32),
                  (1090,1120,60,7,3,0,5,8,32,32),
                  (1010,1070,62,7,3,0,5,8,32,32),
                  (1010,1190,62,7,9,0,5,8,32,32),
                  (2201,2204,28,7,2,0,5,8,0,4096),
                  (990,2210,16,7,1,0,0,0,0,0)]
        data=vt.HEADER.pack(b"EVQAVT01",len(trace),0)+b"".join(vt.EVENT.pack(*v)for v in trace)
        clocks=[]
        for i,x in enumerate(trace):
            end=(2200 if x[2]>=57 else x[1])*1000
            clocks.append(dict(bar=0,index=i,qpc_us=x[1],before_ns=end-500,after_ns=end+1500))
        lines=['virgl_render_server[3]: vkr: VIDEO-EVIDENCE decode_cmds=256',
               'virgl_render_server[3]: vkr: EVQC stamp kind=2 serial=1 record=1200000 submit=1250000 ret=1280000 top=1500000 prev=1590000 done=1600000 gpu=1700000 cpu=1700000 error=100 period=1.00']
        report=c.analyze(data,0,clocks,lines)
        self.assertTrue(report['worker'])
        self.assertEqual(report['map-sync-cs_us'],170)
        self.assertEqual(report['cs-pipeline_us'],60)
        self.assertEqual(report['map-other_us'],1030)
        self.assertNotIn('cs-library-lock_us',report)
        self.assertEqual(report['queue_us'],340)
        self.assertEqual(report['transfer_us'],10)
        self.assertEqual(report['pre_submit_us']+report['queue_us']+
                         report['transfer_us']+report['return_us'],report['map_us'])
        clocks[-1]['qpc_us']+=5
        with self.assertRaises(ValueError):
            c.analyze(data,0,clocks,lines)

    def test_unique_copy_in_matching_process_only(self):
        sample='EVQC stamp kind=2 serial=0 record=3100 submit=3200 ret=3300 top=12 prev=15 done=21 gpu=90 cpu=3500 error=25 period=1.00'
        lines=['virgl_render_server[1]: vkr: '+sample,
               'virgl_render_server[2]: vkr: '+sample]
        self.assertEqual(c.stamp(lines,{'2'},3000,4000,10)['record'],3100)
        for pids in ({'1','2'},{'3'}):
            with self.assertRaises(ValueError):
                c.stamp(lines,pids,3000,4000,10)


if __name__=='__main__':
    unittest.main()
