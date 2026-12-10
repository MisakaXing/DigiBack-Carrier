"""Optional true protocol loopback tests; pip install paramiko smbprotocol impacket."""
import base64
import errno
import hashlib
import importlib.util
import io
import socket
import stat
import sys
import tempfile
import threading
import unittest
from pathlib import Path

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"modules/appliance"))
import remote_storage as rs


@unittest.skipUnless(importlib.util.find_spec("paramiko"),"paramiko unavailable")
class SftpWire(unittest.TestCase):
    def test_password_and_scoped_upload(self):
        import paramiko as p

        class Auth(p.ServerInterface):
            def check_auth_password(self,user,password):
                return p.AUTH_SUCCESSFUL if (user,password)==("camera","secret") else p.AUTH_FAILED
            def check_channel_request(self,kind,chanid):
                return p.OPEN_SUCCEEDED if kind=="session" else p.OPEN_FAILED_ADMINISTRATIVELY_PROHIBITED

        with tempfile.TemporaryDirectory() as temp:
            root=Path(temp)
            (root/"store"/"中文").mkdir(parents=True)
            target=root/"store"/"中文"/"photo.jpg"
            key=p.RSAKey.generate(2048)
            pin="SHA256:"+base64.b64encode(hashlib.sha256(key.asbytes()).digest()).decode().rstrip("=")
            class Disk(p.SFTPServerInterface):
                def list_folder(self,path):
                    return [self.attrs(x) for x in (root/path.lstrip("/")).iterdir()]
                def attrs(self,x):
                    attrs=p.SFTPAttributes.from_stat(x.lstat()); attrs.filename=x.name; return attrs
                def open(self,path,flags,attr):
                    import os
                    fd=os.open(root/path.lstrip("/"),flags,0o600)
                    f=os.fdopen(fd,"wb")
                    h=p.SFTPHandle(flags); h.writefile=f
                    return h
                def rename(self,old,new):
                    a,b=[root/x.lstrip("/") for x in (old,new)]
                    if b.exists():
                        return p.SFTPServer.convert_errno(errno.EEXIST)
                    a.rename(b);return p.SFTP_OK
                def remove(self,path):
                    (root/path.lstrip("/")).unlink(); return p.SFTP_OK
            sock=socket.socket()
            sock.bind(("127.0.0.1",0));sock.listen();sock.settimeout(.2)
            port=sock.getsockname()[1]
            stop=threading.Event()
            children=[]
            def run():
                while not stop.is_set():
                    try:
                        s,_=sock.accept()
                    except (socket.timeout,OSError):
                        continue
                    t=p.Transport(s);children.append(t)
                    t.add_server_key(key);t.set_subsystem_handler("sftp",p.SFTPServer,Disk)
                    try:
                        t.start_server(server=Auth())
                    except p.SSHException:
                        t.close()
            thread=threading.Thread(target=run,daemon=True);thread.start()
            try:
                store=rs.Profiles(root/"ftp.json",lambda path,blob:path.write_bytes(blob))
                profile=dict(name="test",protocol="sftp",host="127.0.0.1",port=port,user="camera",password="secret",directory="/store",host_key=pin)
                sid=store.change(profile)["servers"][0]["id"]
                self.assertEqual(rs.browse(store,{"server":sid})["folders"],[{"name":"中文","path":"中文"}])
                data={"server":sid,"folder":"中文"}
                def entry(content):
                    return [("photo.jpg",len(content),lambda:io.BytesIO(content))]
                self.assertEqual(rs.send(store,data,entry(b"photo"))["files"],1)
                self.assertIn("error",rs.send(store,data,entry(b"different")))
                self.assertEqual(target.read_bytes(),b"photo")
                self.assertEqual(list(target.parent.iterdir()),[target])
                preflight=rs.destination_conflicts(store,data,["photo.jpg","not-there.jpg"])
                self.assertEqual(preflight["conflicts"],[{"name":"photo.jpg"}])
                self.assertFalse(preflight["can_replace"])
                denied=rs.send(store,{**data,"conflict_policy":"replace","approved_conflicts":preflight["conflicts"]},entry(b"bad"))
                self.assertIn("error",denied)
                (target.parent/"photo副本1.jpg").write_bytes(b"preexisting copy")
                result=rs.send(store,{**data,"conflict_policy":"copy"},entry(b"copy payload"))
                self.assertEqual(result["files"],1,result)
                self.assertEqual((target.parent/"photo副本2.jpg").read_bytes(),b"copy payload")
                self.assertEqual(target.read_bytes(),b"photo")
            finally:
                stop.set();thread.join(1);sock.close()
                for t in children:t.close()


@unittest.skipUnless(all(importlib.util.find_spec(x) for x in ("smbclient","impacket")),"smbprotocol or impacket unavailable")
class SmbWire(unittest.TestCase):
    def test_smb2_authenticated_scoped_upload(self):
        from impacket.smbserver import SimpleSMBServer
        from impacket import smb3structs, nt_errors
        from impacket.ntlm import compute_lmhash,compute_nthash
        with tempfile.TemporaryDirectory() as temp:
            root=Path(temp)
            (root/"photos"/"中文").mkdir(parents=True)
            target=root/"photos"/"中文"/"photo.jpg"
            daemon=SimpleSMBServer(listenAddress="127.0.0.1",listenPort=0)
            daemon.setSMB2Support(True)
            # Synthetic peer reports STATUS_NO_SUCH_FILE for a missing object
            # during CREATE; actual Windows-style "not found" errno mapping.
            def create(conn_id,server,request):
                commands,packets,status=original(conn_id,server,request)
                if status==nt_errors.STATUS_NO_SUCH_FILE:
                    status=nt_errors.STATUS_OBJECT_NAME_NOT_FOUND
                return commands,packets,status
            original=daemon.getServer().hookSmb2Command(smb3structs.SMB2_CREATE,create)
            daemon.addShare("PHOTOS",str(root/"photos"))
            daemon.addCredential("camera",0,compute_lmhash("secret").hex(),compute_nthash("secret").hex())
            port=daemon.getServer().server_address[1]
            t=threading.Thread(target=daemon.start,daemon=True);t.start()
            try:
                store=rs.Profiles(root/"ftp.json",lambda path,blob:path.write_bytes(blob))
                profile=dict(name="test",protocol="smb",host="127.0.0.1",port=port,user="camera",password="secret",share="PHOTOS")
                sid=store.change(profile)["servers"][0]["id"]
                rootid=store.change({**profile,"share":"","directory":"/"})["saved_id"]
                namespace=rs.browse(store,{"server":rootid})
                self.assertTrue(namespace["namespace_root"])
                self.assertTrue(rs.probe(store,{"server":rootid}).get("browse_only"))
                self.assertEqual(namespace["folders"],[{"name":"PHOTOS","path":"PHOTOS"}])
                child=rs.browse(store,{"server":rootid,"folder":"PHOTOS"})
                self.assertEqual(child["folders"],[{"name":"中文","path":"PHOTOS/中文"}])
                self.assertFalse(child["namespace_root"])
                self.assertIn("error",rs.send(store,{"server":rootid},[]))
                self.assertEqual(rs.browse(store,{"server":sid})["folders"],[{"name":"中文","path":"中文"}])
                data={"server":sid,"folder":"中文"}
                def entry(content):
                    return [("photo.jpg",len(content),lambda:io.BytesIO(content))]
                result=rs.send(store,{"server":rootid,"folder":"PHOTOS/中文"},entry(b"photo"))
                self.assertEqual(result["files"],1,result)
                result=rs.send(store,data,entry(b"replacement"))
                self.assertIn("error",result)
                self.assertEqual(target.read_bytes(),b"photo")
                self.assertEqual(list(target.parent.iterdir()),[target])
                preflight=rs.destination_conflicts(store,data,["photo.jpg","not-there.jpg"])
                self.assertEqual(preflight["conflicts"],[{"name":"photo.jpg"}])
                self.assertFalse(preflight["can_replace"])
                denied=rs.send(store,{**data,"conflict_policy":"replace","approved_conflicts":preflight["conflicts"]},entry(b"bad"))
                self.assertIn("error",denied)
                (target.parent/"photo副本1.jpg").write_bytes(b"preexisting copy")
                result=rs.send(store,{**data,"conflict_policy":"copy"},entry(b"copy payload"))
                self.assertEqual(result["files"],1,result)
                self.assertEqual((target.parent/"photo副本2.jpg").read_bytes(),b"copy payload")
                self.assertEqual(target.read_bytes(),b"photo")
            finally:
                daemon.getServer().shutdown();daemon.getServer().server_close();t.join(1)
