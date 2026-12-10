"""Adapter contracts without pretending a mock is a NAS interoperability test."""
import io
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock,patch,MagicMock
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"modules/appliance"))
import remote_storage as r


class Adapters(unittest.TestCase):
    def test_sftp_pin_rejects_wrong_before_auth(self):
        paramiko=Mock();paramiko.MissingHostKeyPolicy=object
        pin="SHA256:"+"a"*43
        ssh=paramiko.SSHClient.return_value
        def handshake(*args,**kwargs):
            policy=ssh.set_missing_host_key_policy.call_args.args[0]
            policy.missing_host_key(None,"host",Mock(asbytes=lambda:b"unknown"))
        ssh.connect.side_effect=handshake
        with patch.dict(sys.modules,{"paramiko":paramiko}),self.assertRaisesRegex(ValueError,"指纹不匹配"):
            r.SFTP(dict(host_key=pin,host="localhost",port=22,user="a",password="x"))
        ssh.open_sftp.assert_not_called()
        ssh.close.assert_called_once()
    def test_sftp_rename_collision_preserves_target(self):
        obj=object.__new__(r.SFTP); obj.c=Mock()
        obj.c.open.return_value=io.BytesIO()
        obj.c.rename.side_effect=FileExistsError()
        with self.assertRaises(FileExistsError):
            obj.put("/folder","a.jpg",io.BytesIO(b"a"),1)
        temp=obj.c.open.call_args.args[0]
        self.assertEqual(obj.c.open.call_args.args[1],"wx")
        obj.c.rename.assert_called_once_with(temp,"/folder/a.jpg")
        obj.c.remove.assert_called_once_with(temp)
        obj.c.posix_rename.assert_not_called()
    def test_smb_destination_and_no_replace(self):
        obj=object.__new__(r.SMB);obj.s=Mock();obj.root=r"\\nas\photos";obj.opts={}
        obj.s.open_file.return_value=io.BytesIO()
        obj.s.rename.side_effect=FileExistsError()
        with self.assertRaises(FileExistsError):
            obj.put("/中文","a.jpg",io.BytesIO(b"a"),1)
        temp=obj.s.open_file.call_args.args[0]
        self.assertEqual(obj.s.open_file.call_args.args[1],"xb")
        obj.s.rename.assert_called_once_with(temp,obj.root+"\\中文\\a.jpg")
        obj.s.remove.assert_called_once_with(temp)
        obj.s.replace.assert_not_called()
    def test_disappeared_unlisted_subdirectory(self):
        client=Mock();client.directories.side_effect=[["allowed"],["real"]]
        with self.assertRaisesRegex(ValueError,"远程文件夹"):
            r.checked_folder(client,{"directory":"/album"},"allowed/link")
        self.assertEqual([c.args[0] for c in client.directories.call_args_list],["/album","/album/allowed"])
    def test_dav_no_green_for_403_multistatus(self):
        c=object.__new__(r.DAV); c.host="localhost";c.port=443
        c.req=Mock(return_value=b'<multistatus xmlns="DAV:"><response><href>/album/</href><propstat><prop><resourcetype><collection/></resourcetype></prop><status>HTTP/1.1 403 Forbidden</status></propstat></response></multistatus>')
        with self.assertRaisesRegex(ValueError,"拒绝"):
            c.directories("/album")
    def test_dav_rejects_unowned_partial(self):
        c=object.__new__(r.DAV);c.req=Mock(side_effect=r.DavStatus(412,"existing"))
        with self.assertRaises(r.DavStatus):
            c.put("/","a",io.BytesIO(),0)
        self.assertEqual(c.req.call_count,1)
    def test_progress_tracks_successfully_consumed_blocks_and_rate(self):
        now=[0.0]; events=[]
        meter=r.SendMeter(6,events.append,lambda:now[0])
        meter.advance(force=True)
        reader=r.SizedReader(io.BytesIO(b"abcdef"),6,meter.advance)
        self.assertEqual(reader.read(2),b"ab")
        self.assertEqual(events[-1]["sent_bytes"],0)
        now[0]=0.25
        self.assertEqual(reader.read(2),b"cd")
        self.assertEqual(events[-1],{"event":"transfer","sent_bytes":2,"total_bytes":6,"bytes_per_second":8})
        # Simulate the second write failing: no next read, no credit for it.
        self.assertEqual(meter.sent,2)

    def test_size_change(self):
        for src,expected in [(b"a",3),(b"12345",2)]:
            prox=r.SizedReader(io.BytesIO(src),expected)
            with self.assertRaisesRegex(ValueError,"大小发生变化"):
                r.copy(prox,io.BytesIO())
