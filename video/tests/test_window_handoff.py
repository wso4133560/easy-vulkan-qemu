from pathlib import Path
import sys
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from window_handoff import analyze


def packet(n=1, owner=5, slot=0, shift=0):
    def event(phase, a, b, status=1, worker=False):
        return dict(stage='frame-'+phase,start=a+shift,end=b+shift,us=b-a,
                    pid=9,session=owner,seq=n,view=n,info=slot,aux=status,thread=2 if worker else 1)
    return [
        event('submit',1,5,2 if n==1 else 1),
        dict(event('extent',1,6,540),info=960),
        event('fence',8,30,worker=True),
        event('queued',10,20),
        event('written',8,35,worker=True),
        event('consumed',38,39,8),
        event('return',41,46),event('wake',36,37)]


class TestHandoff(unittest.TestCase):
    def test_queue_is_not_present(self):
        records=packet()+packet(2,shift=50)+packet(1,6,1,50)
        rows=analyze(records[::-1])
        self.assertEqual(len(rows),3)
        for row in rows:
            self.assertTrue(row['queued_before_write'] and row['kernel_waited'])
            self.assertFalse(row['present_before_write'])

    def test_late_stale_or_mixed(self):
        for i,field,val in [(7,'aux',0),(7,'info',9),(7,'thread',2),(7,'start',34),(7,'end',41),(5,'aux',0),(5,'aux',3),(5,'view',2),(0,'info',3),
                            (2,'aux',0),(3,'aux',0),(4,'thread',1),(4,'end',48),
                            (5,'session',7),(6,'aux',0),(6,'start',26),(6,'pid',1)]:
            z=packet()
            z[i][field]=val
            with self.subTest(i=i,field=field), self.assertRaises(ValueError):
                analyze(z)
        for name in ['frame-fallback','blt-source','frame-route','error']:
            with self.assertRaises(ValueError):
                analyze(packet()+[dict(stage=name)])

    def test_invalid_identity_and_clocks(self):
        for field in ('pid','session','seq','thread'):
            with self.subTest(field=field),self.assertRaises(ValueError):
                analyze([dict(row,**{field:0}) for row in packet()])
        with self.assertRaises(ValueError):
            analyze(packet()+[dict(row,seq=1) for row in packet(2,shift=80)])
        z=packet()
        z[4]['start']+=1
        with self.assertRaises(ValueError):
            analyze(z)

    def test_incomplete_duplicate_reused(self):
        z=packet()
        for i in range(len(z)):
            with self.assertRaises(ValueError):
                analyze(z[:i]+z[i+1:])
            with self.assertRaises(ValueError):
                analyze(z+[z[i]])
        for extra in [packet(2,shift=37),packet(2,shift=40),packet(3,shift=50),packet(2,slot=2,shift=60)]:
            with self.assertRaises(ValueError):
                analyze(z+extra)


if __name__=='__main__':
    unittest.main()
