"""Unit tests for the isolated desktop handoff timing."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "desktop"))
import composition_handoff as timing


class HandoffTest(unittest.TestCase):
    def test_open_selects_resource_not_registration_order(self):
        first = dict(width=960,height=540,read=35.,open_start=18.,submit=5.)
        other = dict(first,read=20.,open_start=17.,submit=6.)
        self.assertIs(timing.first_draw([first,other]),other)
        self.assertIsNone(timing.first_draw([dict(first,read=None)]))

    def test_token_requires_single_scoped_record(self):
        a = dict(key=3, surface=57, count=4, pid=8, tid=12, ms=11.)
        b = dict(a, tid=13)
        self.assertIs(timing.single([a,b],8,12,10.,12.),a)
        self.assertIsNone(timing.single([a,dict(a,key=4)],8,12,10.,12.))
        self.assertIsNone(timing.single([a],8,12,12.,13.))

    def test_only_enclosing_span(self):
        def e(t,k,tid=1):
            return dict(ms=t, id=k, tid=tid)
        events=[e(1,10),e(5,12),e(10,10),e(11,12,2),e(13,12)]
        self.assertEqual(timing.enclosing(events,10,12,1,12),(10,13))
        self.assertIsNone(timing.enclosing(events,10,12,1,6))
        self.assertIsNone(timing.enclosing(events[:-1],10,12,1,11))

    def test_reject_ambiguous_enclosure(self):
        events=[dict(ms=t,id=k,tid=1)for t,k in [(1,10),(2,10),(5,12)]]
        self.assertIsNone(timing.enclosing(events,10,12,1,3))

    def test_no_negative_wait(self):
        self.assertEqual(timing.portion(5.,17.,(3.,8.)),3.)
        self.assertEqual(timing.portion(5.,17.,(19.,20.)),0.)
        self.assertIsNone(timing.portion(5.,17.,None))

    def test_token_uses_call_scope(self):
        submit=dict(pid=8,tid=10)
        event=dict(ms=1.5,id=201,provider="update",pid=8,tid=10,key=2,
                   width=960,height=540,surface=3,count=4)
        token=timing.matching_token([event,dict(event,tid=6)],submit,(1.,2.))
        self.assertIs(event,token)
        self.assertIsNone(timing.matching_token([event,dict(event,count=7)],submit,(1.,2.)))
        self.assertIsNone(timing.matching_token([dict(event,key=0)],submit,(1.,2.)))
        self.assertIsNone(timing.matching_token([dict(event,width=1024)],submit,(1.,2.)))

    def test_state_requires_tag_surface_and_count(self):
        e=dict(ms=1.5,id=201,provider="update",key=2,surface=3,count=4)
        state=dict(e,ms=2.,id=301)
        self.assertEqual(timing.transitions([state,dict(state,key=7),
            dict(state,count=5),dict(state,surface=7),dict(state,ms=1.)],e),[state])

    def test_reused_dxgi_tid_is_not_same_process(self):
        item=dict(ms=1.5,pid=7,tid=10)
        self.assertIsNone(timing.single([item],8,10,1.,2.))
