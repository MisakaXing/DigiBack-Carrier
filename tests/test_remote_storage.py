import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
from urllib.parse import urlsplit,unquote

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"modules/appliance"))
import remote_storage as rs


class Store(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.path=Path(self.temp.name)/"ftp-servers.json"
        self.p=rs.Profiles(self.path,lambda path,data:path.write_bytes(data))
        self.sample={"name":"My NAS","host":"localhost","protocol":"webdav","user":"alice","password":"secret"}
    def save(self,row=None):
        return self.p.change(row or self.sample)["servers"][0]["id"]
    def test_private(self):
        sid=self.save()
        self.assertNotIn("secret",json.dumps(self.p.summary()))
        self.p.change({**self.sample,"id":sid,"password":"changed"})
        self.p.change({k:v for k,v in {**self.sample,"id":sid,"name":"My NAS #2"}.items() if k!="password"})
        self.assertEqual(self.p.get(sid)["password"],"changed")
        with self.assertRaises(ValueError):
            self.p.change({**{k:v for k,v in self.sample.items() if k!="password"},"id":sid,"host":"other"})
        self.p.change({"server":sid},delete=True)
        self.assertFalse(self.p.rows())
    def test_new_or_changed_name_must_be_printable_ascii(self):
        for name in ("中文","ＮＡＳ","work🦆","office\nNAS","办公室 NAS"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.save({**self.sample,"name":name})
        sid=self.save({**self.sample,"name":"NAS #2 [media]","user":"相册","directory":"/照片","password":"秘密"})
        self.assertEqual(self.p.get(sid)["directory"],"/照片")
        self.assertEqual(self.p.get(sid)["password"],"秘密")
        with self.assertRaises(ValueError):
            self.p.change({**self.sample,"id":sid,"name":"新名称"})
        self.assertEqual(self.p.get(sid)["name"],"NAS #2 [media]")

    def test_legacy_name_can_be_kept_without_migration(self):
        old={**rs.clean(self.sample),"id":"legacy","name":"工作 NAS"}
        self.p.other.write_text(json.dumps([old],ensure_ascii=False))
        exact=self.p.other.read_bytes()
        self.assertEqual(self.p.summary()["servers"][0]["name"],"工作 NAS")
        self.assertEqual(self.p.other.read_bytes(),exact)
        self.p.change({**old,"directory":"/新位置"})
        self.assertEqual(self.p.get("legacy")["name"],"工作 NAS")
        self.assertEqual(self.p.get("legacy")["directory"],"/新位置")
        self.p.change({**old,"name":"Work NAS"})
        self.assertEqual(self.p.get("legacy")["name"],"Work NAS")

    def test_long_legacy_whitespace_name_kept_exactly(self):
        original="  "+"长"*100+"  "
        old={**rs.clean(self.sample),"id":"legacy-long","name":original}
        self.p.other.write_text(json.dumps([old],ensure_ascii=False))
        self.p.change({**old,"directory":"/另一个目录"})
        self.assertEqual(self.p.get(old["id"])["name"],original)
        with self.assertRaises(ValueError):
            self.p.change({**old,"name":original.strip()})
        with rs.connection(self.p.get(old["id"])) as adapter:
            self.assertIsInstance(adapter,rs.DAV)

    def test_migration_non_destructive(self):
        raw={"id":"old","name":"相机","host":"localhost","port":21,"tls":True,"password":"secret","user":"old","directory":"/incoming"}
        self.path.write_text(json.dumps([raw]))
        before=self.path.read_bytes()
        self.assertEqual(self.p.get("old")["protocol"],"ftps")
        self.save()
        self.assertEqual(before,self.path.read_bytes())
    def test_unsafe(self):
        for path in ("../outside","x/../y","/root","x//y","foo\\bar","bad\n"):
            with self.subTest(path=path),self.assertRaises(ValueError):
                rs.relative(path)
        for host in ("user@host","https://host","host:123","weird\n"):
            with self.assertRaises(ValueError):
                rs.clean({**self.sample,"host":host})
    def test_bounds(self):
        with self.assertRaises(RuntimeError):
            list(rs.bounded(range(rs.LIMIT+1)))
    def test_dependency(self):
        with patch.object(rs.importlib,"import_module",side_effect=ImportError):
            self.assertFalse(rs.supported("smb"))
            self.assertFalse(rs.supported("sftp"))
            self.assertTrue(rs.supported("webdav"))
    def test_profile_list_never_imports_transport_packages(self):
        self.save({**self.sample,"protocol":"sftp"})
        with patch.object(rs.importlib.util,"find_spec",return_value=object()) as detect, patch.object(rs.importlib,"import_module",side_effect=AssertionError("transport import forbidden")):
            result=self.p.summary()
        self.assertTrue(result["servers"][0]["supported"])
        self.assertEqual({c.args[0] for c in detect.call_args_list},{"smbclient","paramiko"})
        self.assertEqual(detect.call_count,2)

    def test_listing_cli_does_not_require_appliance_bootstrap(self):
        dest=Path(self.temp.name)
        host=Path(rs.__file__).parent
        for script in ("remote_storage.py","album-share.py"):
            source=(host/script).read_text()
            if script=="album-share.py":
                source=source.replace("/userdata/phaseone/storage/ftp-servers.json",str(self.path))
            (dest/script).write_text(source)
        for name in ("smbclient","paramiko","photo_storage","package_h25_iiq"):
            (dest/(name+".py")).write_text("raise AssertionError('should not import for remote-list')")
        self.path.write_text(json.dumps([{"id":"legacy","protocol":"sftp","tls":False,"name":"A NAS","password":"NO_OUTPUT"}]))
        run=subprocess.run([sys.executable,str(dest/"album-share.py"),"remote-list"],input="{}",capture_output=True,text=True,check=True,timeout=3)
        self.assertNotIn("NO_OUTPUT",run.stdout)
        self.assertEqual(json.loads(run.stdout)["servers"][0]["name"],"A NAS")

    def test_empty_bad(self):
        with self.assertRaises(ValueError):
            self.p.get("missing")
        with self.assertRaises(ValueError):
            self.p.change({"server":""},delete=True)


class Web(BaseHTTPRequestHandler):
    def log_message(self,*args):
        pass
    def answer(self,status,data=b""):
        self.send_response(status); self.send_header("Content-Length",str(len(data))); self.end_headers()
        if data:
            self.wfile.write(data)
    def do_PROPFIND(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        if self.headers.get("Authorization")!="Basic YTpi":
            return self.answer(401)
        if self.path!="/incoming/" or self.headers["Depth"]!="1":
            return self.answer(404)
        items=[]
        for href,coll in (("/incoming/",True),("/incoming/album%20A/",True),("https://foreign.invalid/incoming/foreign/",True),("/etc/",True),("/incoming/p.jpg",False)):
            items.append(f'<response><href>{href}</href><propstat><prop><resourcetype>{"<collection/>" if coll else ""}</resourcetype></prop><status>HTTP/1.1 200 OK</status></propstat></response>')
        self.answer(207,('<multistatus xmlns="DAV:">'+''.join(items)+'</multistatus>').encode())
    def do_MKCOL(self):
        if self.headers.get("Authorization")!="Basic YTpi":
            return self.answer(401)
        if self.path in self.server.files:
            return self.answer(405)
        self.server.files[self.path]=None
        self.answer(201)
    def do_PUT(self):
        data=self.rfile.read(int(self.headers["Content-Length"]))
        if self.headers.get("Authorization")!="Basic YTpi":
            return self.answer(401)
        if getattr(self.server,"deny_write",False):
            return self.answer(403)
        if self.headers.get("If-None-Match")!="*" or self.path in self.server.files:
            return self.answer(412)
        self.server.files[self.path]=data
        self.answer(201)
    def do_OPTIONS(self):
        self.send_response(200)
        self.send_header("Content-Length","0")
        if getattr(self.server,"class2",False):self.send_header("DAV","1, 2")
        self.end_headers()
    def tag(self,path):
        return '"'+str(self.server.files[path].hex())+'"'
    def do_HEAD(self):
        if self.path not in self.server.files:return self.answer(404)
        self.send_response(200)
        self.send_header("ETag",self.tag(self.path))
        self.send_header("Content-Length",str(len(self.server.files[self.path])))
        self.end_headers()
    def do_LOCK(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        if self.path not in self.server.files or self.headers["If-Match"]!=self.tag(self.path):
            return self.answer(412)
        self.server.token="<urn:uuid:73dcf07a-99d8-40d8-a9b7-2a6844b5541e>"
        self.server.locked=self.path
        self.send_response(200)
        self.send_header("Lock-Token",self.server.token)
        self.send_header("Content-Length","0")
        self.end_headers()
    def do_UNLOCK(self):
        if self.path!=self.server.locked or self.headers["Lock-Token"]!=self.server.token:return self.answer(409)
        self.server.locked=None
        return self.answer(204)
    def do_MOVE(self):
        dest=urlsplit(self.headers["Destination"]).path
        if self.headers["Overwrite"]=="T":
            if getattr(self.server,"mutate_before_move",False):self.server.files[dest]=b"other writer"
            if dest!=self.server.locked or self.headers["If"]!=f'<{self.headers["Destination"]}> ({self.server.token} [{self.tag(dest)}])':
                return self.answer(412)
            self.server.files[dest]=self.server.files.pop(self.path)
            return self.answer(204)
        if self.headers["Overwrite"]!="F" or dest in self.server.files:
            return self.answer(412)
        self.server.files[dest]=self.server.files.pop(self.path)
        self.answer(201)
    def do_GET(self):
        self.answer(200,self.server.files[self.path])
    def do_DELETE(self):
        if getattr(self.server,"deny_delete",False):
            return self.answer(403)
        self.server.files.pop(self.path,None)
        self.answer(204)


@unittest.skipUnless(shutil.which("openssl"),"openssl unavailable")
class DavLoopback(unittest.TestCase):
    save=Store.save
    def setUp(self):
        Store.setUp(self)
        tlsdir=Path(self.temp.name)
        cert,key=tlsdir/"cert",tlsdir/"key"
        subprocess.run(["openssl","req","-x509","-newkey","rsa:2048","-nodes","-subj","/CN=localhost","-addext","subjectAltName=DNS:localhost","-days","1","-keyout",str(key),"-out",str(cert)],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,check=True)
        self.server=ThreadingHTTPServer(("127.0.0.1",0),Web)
        ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(cert,key)
        self.server.socket=ctx.wrap_socket(self.server.socket,server_side=True)
        self.server.files={}
        t=threading.Thread(target=self.server.serve_forever,daemon=True);t.start()
        self.addCleanup(self.server.server_close);self.addCleanup(self.server.shutdown)
        self.trust=patch.dict(os.environ,{"SSL_CERT_FILE":str(cert)})
        self.row={**self.sample,"user":"a","password":"b","port":self.server.server_port,"directory":"/incoming"}
    def test_mkdir(self):
        sid=self.save({"name":"NAS","host":"localhost","protocol":"webdav","port":self.server.server_port,
                       "user":"a","password":"b","directory":"/incoming"})
        data={"server":sid,"folder":"album A","name":"Shoot 1"}
        with self.trust:
            self.assertEqual(rs.mkdir(self.p,data),{"folder":"album A/Shoot 1"})
            self.assertIn("/incoming/album%20A/Shoot%201",self.server.files)
            with self.assertRaises(ValueError):
                rs.mkdir(self.p,data)

    def test_conflict_preflight_and_copy(self):
        sid=self.save(self.row)
        data={"server":sid}
        self.server.files["/incoming/p.jpg"]=b"original"
        with self.trust:
            result=rs.destination_conflicts(self.p,data,["p.jpg","untouched.jpg"])
            self.assertEqual(result["conflicts"],[{"name":"p.jpg"}])
            self.assertFalse(result["can_replace"])
            self.assertEqual(result["destination_mode"],"direct")
            self.assertEqual(self.server.files,{"/incoming/p.jpg":b"original"})
            entries=[("p.jpg",4,lambda:io.BytesIO(b"copy"))]
            self.assertIn("error",rs.send(self.p,{**data,"conflict_policy":"replace"},entries))
            self.assertEqual(rs.send(self.p,{**data,"conflict_policy":"copy"},entries)["files"],1)
            self.assertEqual(self.server.files["/incoming/p.jpg"],b"original")
            self.assertEqual(self.server.files["/incoming/p%E5%89%AF%E6%9C%AC1.jpg"],b"copy")

    def test_conditional_class2_replace(self):
        sid=self.save(self.row)
        self.server.class2=True
        path="/incoming/p.jpg"
        with self.trust:
            for attack in ("none","stale","move-race"):
                self.server.files[path]=b"initial"
                request={"server":sid}
                result=rs.destination_conflicts(self.p,request,["p.jpg"])
                self.assertTrue(result["can_replace"])
                self.assertFalse(getattr(self.server,"locked",None))
                request.update(conflict_policy="replace",approved_conflicts=result["conflicts"])
                if attack=="stale":self.server.files[path]=b"updated"
                self.server.mutate_before_move=attack=="move-race"
                sent=rs.send(self.p,request,[("p.jpg",3,lambda:io.BytesIO(b"new"))])
                self.assertEqual(sent["files"],int(attack=="none"),sent)
                self.assertEqual(self.server.files,{path:{"none":b"new","stale":b"updated","move-race":b"other writer"}[attack]})
                self.assertFalse(getattr(self.server,"locked",None))

    def test_live(self):
        sid=self.save(self.row)
        with self.assertRaisesRegex(ValueError,"证书"):
            rs.browse(self.p,{"server":sid})
        entries=[("一.jpg",5,lambda:io.BytesIO(b"hello"))]
        with self.trust:
            self.assertEqual(rs.browse(self.p,{"server":sid})["folders"],[{"name":"album A","path":"album A"}])
            self.assertEqual(rs.send(self.p,{"server":sid,"folder":"album A"},entries)["files"],1)
            result=rs.send(self.p,{"server":sid,"folder":"album A"},[("一.jpg",5,lambda:io.BytesIO(b"world"))])
            self.assertIn("error",result)
            self.assertEqual(list(self.server.files.values()),[b"hello"])
    def test_probe(self):
        sid=self.save(self.row)
        with self.trust:
            self.assertEqual(rs.probe(self.p,{"server":sid})["status"],"green")
        self.assertFalse(self.server.files)
        with self.assertRaisesRegex(ValueError,"证书"):
            rs.browse(self.p,{"server":sid})
        self.assertEqual(rs.probe(self.p,{"server":sid})["status"],"red")

    def test_probe_refused_is_red(self):
        import socket
        with socket.socket() as sock:
            sock.bind(("127.0.0.1",0))
            sid=self.save({**self.row,"port":sock.getsockname()[1]})
            result=rs.probe(self.p,{"server":sid})
        self.assertEqual(result["status"],"red")
        self.assertNotIn("residue",result)

    def test_probe_cleanup_failure_reports_residue(self):
        sid=self.save(self.row)
        self.server.deny_delete=True
        with self.trust:
            result=rs.probe(self.p,{"server":sid})
        self.assertEqual((result["status"],result["residue"]),("yellow",True))
        names=list(self.server.files)
        self.assertEqual(len(names),1)
        self.assertRegex(names[0],r"^/incoming/\.digiback-probe-[a-f0-9]{32}$")

    def test_probe_distinguishes_bad_password_from_write_acl(self):
        wrong=self.save({**self.row,"password":"DO_NOT_LEAK"})
        good=self.p.change({**self.row,"name":"second name"})["saved_id"]
        self.server.deny_write=True
        with self.trust:
            denied_auth=rs.probe(self.p,{"server":wrong})
            denied_write=rs.probe(self.p,{"server":good})
        self.assertEqual(denied_auth,{"status":"yellow","message":"服务器拒绝认证，请检查账号和密码"})
        self.assertEqual(denied_write,{"status":"yellow","message":"服务器拒绝写入，请检查目录权限"})
        self.assertFalse(self.server.files)

    def test_denied(self):
        sid=self.save({**self.row,"password":"DO_NOT_LEAK"})
        with self.trust,self.assertRaisesRegex(ValueError,"拒绝"):
            rs.browse(self.p,{"server":sid})


if __name__=="__main__":
    unittest.main()
