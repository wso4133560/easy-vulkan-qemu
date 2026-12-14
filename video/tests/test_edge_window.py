"""Window readback pairing, including worker Map and callback thread ownership."""
from pathlib import Path
import sys
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
import edge_window as w

def events():
    def e(stage,start,end,thread=2,seq=4,aux=540):
        return dict(pid=9,view=17,seq=seq,thread=thread,start=start,end=end,
                    us=end-start,stage=stage,info=960,aux=aux)
    return [e('present',10,91,seq=0),e('blt-submit',12,20),e('blt-wait',23,80,3),
            e('blt-copy',81,90,3,aux=960*540*4)]

class WindowTest(unittest.TestCase):
    def test_worker(self):
        rows=events()
        rows.append(dict(rows[1],seq=5))
        self.assertEqual(w.join(rows,rows[2]),(rows[1],rows[3],rows[0]))

    def test_reject_unowned(self):
        for i,key in [(0,'thread'),(1,'info'),(1,'seq'),(3,'aux'),(3,'thread'),(3,'view'),(1,'pid')]:
            rows=events()
            rows[i][key]+=1
            with self.assertRaises(ValueError):
                w.join(rows,rows[2])

    def test_ambiguous(self):
        for i in range(4):
            rows=events()
            with self.assertRaises(ValueError):
                w.join(rows+[rows[i]],rows[2])

    def test_out_of_order(self):
        for i,k,v in [(1,'end',24),(3,'start',79),(0,'end',88)]:
            rows=events()
            rows[i][k]=v
            with self.assertRaises(ValueError):
                w.join(rows,rows[2])

    def test_publication_must_follow_copy_and_lock(self):
        p, sub, wait, cpu = events()
        lock = dict(sub, stage='blt-lock', start=21, end=26, us=5, session=1)
        src = dict(sub, stage='blt-source', start=11, end=91, us=80)
        self.assertEqual(w.ownership([lock,src],sub,cpu,p),
                         dict(lock_us=5,before_write_us=55,after_copy_us=1,release_us=65))
        for rows in ([lock,lock,src], [lock,dict(src,seq=3)], [dict(lock,session=0),src],
                     [dict(lock,end=83),src], [lock,dict(src,end=89)], [dict(lock,thread=3),src]):
            with self.assertRaises(ValueError):
                w.ownership(rows,sub,cpu,p)

    def test_callback_chain(self):
        p = events()[0]
        lock = dict(p, stage='km-lock', start=92, end=92)
        cb = dict(p, stage='km-present', start=92, end=102)
        self.assertEqual(w.callback_table([p, cb, lock]).get(id(p)), cb)
        for invalid in [[], [cb], [lock, dict(cb, thread=3)], [dict(lock, pid=7), cb],
                        [dict(lock, end=97), cb], [dict(p, start=91, end=92), lock, cb]]:
            self.assertIsNone(w.callback_table([p, *invalid]).get(id(p)))

    def test_commit_clipping(self):
        d = events()
        d.extend([dict(d[0],stage='km-lock',start=91,end=92),
                  dict(d[0],stage='km-present',start=93,end=116)])
        c = dict(name=w.edge.COMMIT,pid=9,tid=2,gpu_main=True,ts=12,us=111)
        costs = w.commit_occupancy([c, dict(c,ts=15)],d,9,35,101)
        self.assertEqual(costs, dict(commits=2,commit_us=66,present_us=56,km_lock_us=1,
                         km_present_us=8,blt_wait_us=45,blt_copy_us=9,map_960x540_us=45))
        unrelated = w.commit_occupancy([dict(c,tid=5)],d,9,35,101)
        self.assertEqual(unrelated['present_us']+unrelated['blt_wait_us'],0)
        with self.assertRaises(ValueError):
            w.commit_occupancy([c],d+[d[0]],9,35,101)

if __name__=='__main__':
    unittest.main()
