"""The observer must identify its own failures as well as renderer errors."""
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'tools'/'desktop'))
try:
    import numpy as np
except ImportError:
    sys.exit(77)
import delivery as d
import compare
import evidence
import edge


def stream(n):
    s=np.zeros(n,dtype=d.SAMPLE)
    s["w"]=1024
    s["h"]=768
    s["seq"]=np.arange(12,12+n)
    s["begin"]=s["sample"]=s["end"]=np.arange(n)*40000
    return s


class Observe(unittest.TestCase):
    def test_canvas_only_does_not_silently_disable_host_checks(self):
        with TemporaryDirectory() as tmp:
            root=Path(tmp)
            self.assertEqual([k for k,_ in compare.levels(root,False)],["input","output"])
            with self.assertRaises(ValueError):
                compare.levels(root,True)
            (root/"client").mkdir()
            path=root/"client/desktop-web.bin"
            stream(2).tofile(path)
            self.assertEqual(compare.levels(root,True),[("canvas",path)])
            self.assertEqual([k for k,_ in compare.levels(root,False)],["input","output","canvas"])
            (root/"vnc.bin").touch()
            with self.assertRaises(ValueError):
                compare.levels(root,True)

    def test_sequence_and_clock(self):
        with TemporaryDirectory() as tmp:
            path=Path(tmp)/'frames.bin'
            s=stream(4)
            s.tofile(path)
            self.assertEqual(len(d.read(path)),4)
            for name,value in [('seq',51),('sample',1),('end',2),('h',480)]:
                changed=s.copy()
                changed[name][2]=value
                changed.tofile(path)
                with self.assertRaises(ValueError):
                    d.read(path)
            path.write_bytes(s.tobytes()[:-1])
            with self.assertRaises(ValueError):
                d.read(path)

    def test_reference_is_not_an_ordering_hint(self):
        seq=np.array([15,78,202,202,231],dtype='u1')
        ref=np.broadcast_to(seq[:,None,None,None],(5,12,12,3))
        actual=ref[[1,0,4,3,1]].copy()
        actual[4]=0
        matched,_,_=d.match(ref,actual,10,3)
        self.assertEqual(matched.tolist(),[1,0,4,-1,-1])

    def test_unknown_and_reversal(self):
        ids=[0,0,1,3,2,-1,5,6]
        r=d.transitions(stream(len(ids)),ids,0,7)
        self.assertEqual(r['reversed'],[(3,2)])
        self.assertEqual(r['missing'],[4,7])
        self.assertEqual(r['skipped'],[2])
        self.assertEqual(r['unknown'],1)
        self.assertEqual(r['holds'][0],(0,1,80000))

    def test_marker_checks_both_halves(self):
        s=stream(4)
        for k,n in enumerate([1,78,150,78]):
            bits=[(n>>i)&1 for i in range(8)]
            bars=[1,0,*bits,*(1-b for b in bits),0,1]
            s['rgb'][k,26:70,24:104]=np.repeat(np.array(bars)*210+22,4)[None,:,None]
        s["rgb"][3,48,34]=120
        self.assertEqual(d.numbered(s).tolist(),[1,78,150,-1])

    def test_boundary_pair_requires_equal_content_and_ordered_clocks(self):
        a=stream(4)
        b=a.copy()
        b["sample"]+=1000
        self.assertEqual(evidence.validate_pair(a,b)["transfer_to_egl_us"]["p95"],1000)
        self.assertFalse(evidence.validate_pair(a,b[:-1])["paired"])
        b["rgb"][2,3,5,2]=1
        self.assertFalse(evidence.validate_pair(a,b)["paired"])
        self.assertFalse(evidence.validate_pair(a[1:],a[:3])["paired"])

    def test_sink_is_nested_not_nearest_attempt(self):
        def event(name,t,pts,us):
            return dict(name=name,ts=t,pts=pts,us=us,pid=1,tid=2)
        calls=[event(edge.edge.SUBMIT,100,0,10),event(edge.edge.SUBMIT,116,40000,6),
               event(edge.edge.SINK,117,None,2)]
        self.assertEqual(edge.media_map(edge.submitted(calls),100,40000,2),{1:17})
        calls.append(event(edge.edge.SUBMIT,116,0,6))
        with self.assertRaises(ValueError):
            edge.submitted(calls)
        with self.assertRaises(ValueError):
            edge.media_map([dict(ts=1,pts=45000)],0,40000,150)

    def test_fewer_draws_and_unknowns_are_not_ordered(self):
        a=[dict(sample_us=100,frame=0),dict(sample_us=200,frame=2)]
        b=[dict(begin_us=130,frame=0,detail=11),dict(begin_us=220,frame=2,detail=12)]
        self.assertTrue(evidence.ordered_jobs(a,b)["ordered"])
        self.assertFalse(evidence.ordered_jobs(a,b[:-1])["ordered"])
        b[-1]["detail"]=13
        self.assertFalse(evidence.ordered_jobs(a,b)["ordered"])
        b[-1]["detail"]=12
        a[-1]["frame"]=b[-1]["frame"]=-1
        self.assertFalse(evidence.ordered_jobs(a,b)["ordered"])

    def test_first_observed_no_interpolation(self):
        rows=[dict(sample_us=10,frame=0),dict(sample_us=22,frame=0),
              dict(sample_us=41,frame=-1),dict(sample_us=75,frame=2),
              dict(sample_us=103,frame=1)]
        self.assertEqual(evidence.first(rows,dict(start=10,end=100)),{0:10,2:75})


    def test_unobservable_rectangle(self):
        s=stream(2)
        r=np.zeros((2,540,960,3),dtype='u1')
        with self.assertRaises(ValueError):d.register(s,r,80,110)
        a,b=d.register(s,r,32,114)
        self.assertEqual(a.shape,b.shape)


if __name__=='__main__':
    unittest.main()

