import json, os, subprocess, sys, tempfile, unittest
from pathlib import Path
from unittest.mock import patch
import engine, application, controller

class ManualRollback(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory(); self.addCleanup(self.tmp.cleanup)
        self.base=Path(self.tmp.name).resolve(); self.s=engine.Store(self.base/'app','x','y')
        self.src=self.base/'src'; (self.src/'bin').mkdir(parents=True)
        self.check=[sys.executable,'-c','pass']
        for ver in ['r31','r32']:
            self.install(ver)
        self.s.activate('r31',self.check,self.check)
        self.s.activate('r32',self.check,self.check)
    def install(self,ver):
        (self.src/'bin'/'viewer').write_text(ver)
        pkg=self.base/(ver+'.tgz');engine.pack(self.src,pkg,ver,'x','y');self.s.install(pkg)
    def pairs(self):return self.s.link('current'),self.s.link('previous')
    def test_success_empty_repeat_next_update(self):
        self.assertEqual(application.rollback_info(self.s),dict(active='r32',previous='r31'))
        self.s.rollback(self.check,self.check);self.assertEqual(self.pairs(),('r31',None))
        self.assertEqual(application.rollback_info(self.s),dict(active='r31',previous=None))
        self.assertTrue((self.s.releases/'r32/bin/viewer').is_file())
        with self.assertRaisesRegex(engine.UpdateError,'no previous'):self.s.rollback(self.check,self.check)
        self.install('r33');self.s.activate('r33',self.check,self.check);self.assertEqual(self.pairs(),('r33','r31'))
    def test_health_failure(self):
        with self.assertRaises(engine.UpdateError):self.s.rollback(self.check,[sys.executable,'-c','exit(1)'])
        self.assertEqual(self.pairs(),('r32','r31'));self.assertFalse(self.s.transaction.exists())
    def test_unclean_shutdown_after_consumption_before_commit(self):
        p=os.fork()
        if not p:
            switch=self.s.switch
            def cut(k,v):
                switch(k,v)
                if k=='previous' and v is None:os._exit(77)
            self.s.switch=cut;self.s.rollback(self.check,self.check);os._exit(99)
        self.assertEqual(os.waitpid(p,0)[1],77<<8);self.assertEqual(self.pairs(),('r31',None))
        self.assertTrue(self.s.recover(False));self.assertEqual(self.pairs(),('r32','r31'))
    def test_invalid_candidate_disabled(self):
        (self.s.releases/'r31/bin/viewer').write_text('bad')
        with self.assertRaises(engine.UpdateError):application.rollback_info(self.s)
        self.assertEqual(self.pairs(),('r32','r31'))
    def test_pending_hidden(self):
        self.s.transaction.write_text('{}')
        with self.assertRaises(engine.UpdateError):application.rollback_info(self.s)
    def test_stale_selection(self):
        with patch.object(engine,'Store',return_value=self.s):
            with self.assertRaisesRegex(engine.UpdateError,'版本已改变'):application.rollback_operation('r31','r32')
        self.assertEqual(self.pairs(),('r32','r31'))
    def test_guard_no_previous(self):
        self.s.rollback(self.check,self.check)
        with patch.object(controller,'A',self.s.root),patch.object(controller,'pin') as pin,patch.object(controller.policy,'A',self.s.root),patch.object(controller,'check_hardware',return_value={}),patch.object(controller,'quiet'),patch.object(controller,'save') as save,patch.object(controller.os,'statvfs') as st:
            st.return_value.f_bavail=10**12;st.return_value.f_frsize=1
            controller.guard('r33');save.assert_called_with('baseline.json',dict(old='r31',previous=None,next='r33'))
            self.assertNotIn(None,[i.args[0] for i in pin.call_args_list])
if __name__=='__main__':unittest.main()
