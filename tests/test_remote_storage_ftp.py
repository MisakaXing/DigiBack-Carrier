"""Small loopback FTP/explicit FTPS peer; never connects to a real NAS."""
import io
import os
import posixpath
import shutil
import socket
import socketserver
import ssl
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import patch
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"modules/appliance"))
import remote_storage as rs


class Handler(socketserver.StreamRequestHandler):
    def answer(self,text):
        self.wfile.write((text+"\r\n").encode())
        self.wfile.flush()

    def handle(self):
        self.answer("220 Loopback fixture")
        cwd="/"; data=None; private=False; tls=False
        try:
            while True:
                raw=self.rfile.readline(4096)
                if not raw:
                    return
                cmd,_,arg=raw.decode().rstrip("\r\n").partition(" ")
                if cmd=="AUTH" and arg=="TLS":
                    self.answer("234 Go")
                    self.connection=self.server.ctx.wrap_socket(self.connection,server_side=True)
                    self.rfile=self.connection.makefile("rb")
                    self.wfile=self.connection.makefile("wb")
                    tls=True
                elif cmd=="USER":
                    self.server.auth_tls.append(tls)
                    self.answer("331 Password")
                elif cmd in ("PASS","TYPE","PBSZ","PROT"):
                    if cmd=="PROT":
                        private=arg=="P"
                    self.answer("230 OK" if cmd=="PASS" else "200 OK")
                elif cmd=="CWD":
                    target=posixpath.normpath(posixpath.join(cwd,arg))
                    if target in self.server.dirs:
                        cwd=target
                        self.answer("250 OK")
                    else:
                        self.answer("550 Not directory")
                elif cmd=="PASV":
                    data=socket.socket()
                    data.bind(("127.0.0.1",0));data.listen(1);data.settimeout(3)
                    port=data.getsockname()[1]
                    self.answer("227 Passive (127,0,0,1,%d,%d)"%(port//256,port%256))
                elif cmd in ("MLSD","STOR","RETR"):
                    self.answer("150 Data")
                    conn,_=data.accept();data.close();data=None;conn.settimeout(3)
                    if private:
                        conn=self.server.ctx.wrap_socket(conn,server_side=True)
                    self.server.data_tls.append(private)
                    if cmd=="MLSD":
                        for f in sorted(self.server.dirs):
                            if f!=cwd and posixpath.dirname(f)==cwd:
                                conn.sendall(("Type=dir; "+posixpath.basename(f)+"\r\n").encode())
                        if private:
                            conn=conn.unwrap()
                    elif cmd=="RETR":
                        conn.sendall(self.server.files[posixpath.join(cwd,arg)])
                        if private:
                            conn=conn.unwrap()
                    else:
                        blocks=[]
                        while True:
                            chunk=conn.recv(65536)
                            if not chunk:
                                break
                            blocks.append(chunk)
                        self.server.files[posixpath.join(cwd,arg)]=b"".join(blocks)
                        if private:
                            conn=conn.unwrap()
                    conn.close()
                    self.answer("226 OK")
                elif cmd=="MKD":
                    path=posixpath.join(cwd,arg)
                    if path in self.server.dirs:
                        self.answer("550 Already exists")
                    else:
                        self.server.dirs.add(path)
                        self.answer('257 "'+path+'" created')
                elif cmd=="RMD":
                    self.server.dirs.remove(posixpath.join(cwd,arg));self.answer("250 OK")
                elif cmd=="RNFR":
                    source=posixpath.join(cwd,arg)
                    self.answer("350 OK")
                elif cmd=="RNTO":
                    self.server.files[posixpath.join(cwd,arg)]=self.server.files.pop(source)
                    self.answer("250 OK")
                elif cmd=="DELE":
                    self.server.files.pop(posixpath.join(cwd,arg),None);self.answer("250 OK")
                elif cmd=="QUIT":
                    self.answer("221 Bye");return
                else:
                    self.answer("500 Unsupported")
        finally:
            if data:
                data.close()
            if tls:
                self.connection.close()


@unittest.skipUnless(shutil.which("openssl"),"openssl unavailable")
class LiveFtp(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory(); self.addCleanup(self.temp.cleanup)
        base=Path(self.temp.name)
        cert,key=base/"cert",base/"key"
        subprocess.run(["openssl","req","-x509","-newkey","rsa:2048","-nodes","-subj","/CN=localhost","-addext","subjectAltName=DNS:localhost","-days","1","-keyout",str(key),"-out",str(cert)],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,check=True)
        self.server=socketserver.ThreadingTCPServer(("127.0.0.1",0),Handler)
        self.server.ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER);self.server.ctx.load_cert_chain(cert,key)
        self.server.dirs={"/","/album"};self.server.files={"/album/test.jpg":b"old"}
        self.server.auth_tls=[];self.server.data_tls=[]
        threading.Thread(target=self.server.serve_forever,daemon=True).start()
        self.addCleanup(self.server.server_close);self.addCleanup(self.server.shutdown)
        trust=patch.dict(os.environ,{"SSL_CERT_FILE":str(cert)});trust.start();self.addCleanup(trust.stop)
        self.p=rs.Profiles(base/"ftp-servers.json",lambda p,d:p.write_bytes(d))

    def exercise(self,p):
        sid=self.p.change({"name":"NAS","host":"localhost","protocol":p,"port":self.server.server_address[1]})["servers"][0]["id"]
        self.assertEqual(rs.probe(self.p,{"server":sid})["status"],"green")
        self.assertEqual(self.server.dirs,{"/","/album"})
        self.assertEqual(self.server.files,{"/album/test.jpg":b"old"})
        self.assertEqual(rs.browse(self.p,{"server":sid})["folders"],[{"name":"album","path":"album"}])
        self.assertEqual(rs.mkdir(self.p,{"folder":"album","server":sid,"name":"Session 1"}),{"folder":"album/Session 1"})
        self.assertIn("/album/Session 1",self.server.dirs)
        with self.assertRaises(ValueError):
            rs.mkdir(self.p,{"folder":"album","server":sid,"name":"../bad"})
        res=rs.send(self.p,{"folder":"album","server":sid},[("test.jpg",3,lambda:io.BytesIO(b"new"))])
        self.assertTrue(res.get("files")==1,res)
        self.assertRegex(res["folder"],r"^album/DigiBack-[0-9a-f]{32}$")
        self.assertEqual(self.server.files,{"/album/test.jpg":b"old","/"+res["folder"]+"/test.jpg":b"new"})
        self.assertTrue(all(x==(p=="ftps") for x in self.server.data_tls+self.server.auth_tls))
        rejected=rs.send(self.p,{"folder":"absent","server":sid},[("test.jpg",3,lambda:io.BytesIO(b"new"))])
        self.assertIn("error",rejected)
    def test_ftp(self):
        self.exercise("ftp")
    def test_ftps(self):
        self.exercise("ftps")


if __name__=="__main__":
    unittest.main()
