"""Authenticated remote destination profiles. No shell commands or OS mounts."""
import base64
import contextlib
import fcntl
import ftplib
import hashlib
import hmac
import http.client
import importlib
import importlib.util
import ipaddress
import json
import os
import posixpath
import re
import socket
import ssl
import stat
import time
import uuid
import xml.etree.ElementTree as ET
from pathlib import Path
from urllib.parse import quote, unquote, urlsplit

PORTS = {"smb":445, "sftp":22, "webdav":443, "ftps":21, "ftp":21}
TIMEOUT = 6
LIMIT = 4096
MAX_XML = 2*1024*1024


OPTIONAL_PROTOCOL_DRIVERS = {"sftp":"paramiko", "smb":"smbclient"}


def driver_present(protocol):
    """Cheap installed-package hint; operational validation belongs to connection()."""
    if protocol not in PORTS:
        return False
    driver = OPTIONAL_PROTOCOL_DRIVERS.get(protocol)
    if not driver:
        return True
    try:
        return importlib.util.find_spec(driver) is not None
    except (ImportError, OSError, ValueError):
        return False


def supported(protocol):
    dep = OPTIONAL_PROTOCOL_DRIVERS.get(protocol)
    if protocol not in PORTS:
        return False
    if not dep:
        return True
    try:
        m = importlib.import_module(dep)
        return hasattr(m, "SSHClient" if protocol == "sftp" else "register_session")
    except (ImportError, OSError):
        return False


def text(value, limit=255):
    if not isinstance(value, str) or len(value) > limit or any(ord(c)<32 or ord(c)==127 for c in value):
        raise ValueError("远程存储参数含无效字符或超长")
    return value


def leaf(v):
    text(v)
    if not v or v in (".", "..") or any(c in v for c in '/\\'):
        raise ValueError("远程文件名无效")
    return v


def relative(v):
    text(v, 2048)
    return "/".join(leaf(part) for part in v.split("/")) if v else ""


def clean(row):
    p = row.get("protocol")
    if p not in PORTS:
        raise ValueError("未知的远程存储协议")
    host = text(row.get("host","")).strip().lower()
    try:
        ipaddress.ip_address(host)
    except ValueError:
        if not re.fullmatch(r'(?i)[a-z0-9_-]+(?:\.[a-z0-9_-]+)*\.?',host):
            raise ValueError("请输入主机名或 IP 地址") from None
    port = int(row.get("port") or PORTS[p])
    if not 1 <= port <= 65535:
        raise ValueError("端口必须是 1–65535")
    name = text(row.get("name",""),80).strip()
    if not name:
        raise ValueError("请填写远程存储名称")
    if p=="webdav" and ":" in row.get("user",""):
        raise ValueError("WebDAV 账号不可包含冒号")
    directory = text(row.get("directory") or "/",2048)
    directory = "/" + relative(directory.strip("/"))
    key = text(row.get("host_key",""))
    if key and not re.fullmatch(r"SHA256:[A-Za-z0-9+/]{43}=?", key):
        raise ValueError("SFTP 主机指纹须为 SHA256 格式")
    share = text(row.get("share",""))
    if p == "smb" and not share and directory != "/":
        raise ValueError("SMB 服务器根目录配置无效")
    if p == "smb" and share:
        leaf(share)
        if any(c in share for c in ':*?"<>|'):
            raise ValueError("SMB 共享名称无效")
    return dict(protocol=p,name=name,host=host,port=port,directory=directory,
                share=share,user=text(row.get("user","")),password=text(row.get("password",""),1024),host_key=key)


class Profiles:
    # Keep legacy data authoritative so rollback and old FTP clients still work;
    # other protocols have an independent file and never reach legacy readers.
    def __init__(self, legacy, write):
        self.legacy=Path(legacy)
        self.other=self.legacy.with_name("remote-servers.json")
        self.write=write

    def _read(self,path):
        try:
            return json.loads(path.read_text())
        except FileNotFoundError:
            return []

    def rows(self):
        return [dict(row, protocol="ftps" if row.get("tls") else "ftp") for row in self._read(self.legacy)] + self._read(self.other)

    def summary(self):
        installed={p:driver_present(p) for p in PORTS}
        return {"servers":[dict({k:r[k] for k in ("id","name","host","port","protocol","directory","user","share","host_key") if k in r},supported=installed.get(r["protocol"],False)) for r in self.rows()],
                "protocols":[{"id":p,"supported":installed[p]} for p in PORTS]}

    def get(self, server):
        for row in self.rows():
            if row["id"] == server:
                return row
        raise ValueError("远程存储已移除，请重新选择")

    def change(self, data, delete=False):
        self.legacy.parent.mkdir(parents=True,exist_ok=True)
        with (self.legacy.parent/".ftp-lock").open("a") as lock:
            fcntl.flock(lock,fcntl.LOCK_EX)
            sid=data.get("server") if delete else data.get("id")
            old=self.get(sid) if sid else None
            if delete and not old:
                raise ValueError("请选择远程存储")
            if not old and len(self.rows())>=32:
                raise ValueError("最多保存 32 个远程存储")
            if delete:
                p=old["protocol"]
            else:
                unchanged_name=old is not None and data.get("name")==old["name"]
                draft={**data,"password":data.get("password", (old or {}).get("password",""))}
                if unchanged_name:
                    draft["name"]="Existing storage"
                row=clean(draft)
                if unchanged_name:
                    row["name"]=old["name"]
                elif any(not 0x20 <= ord(ch) <= 0x7e for ch in row["name"]):
                    raise ValueError("新建或修改的名称只能使用英文字母、数字、空格和英文符号")
                p=row["protocol"]
                if old and old["protocol"]!=p:
                    raise ValueError("更换协议请新建远程存储")
                if old and "password" not in data and (old["host"],old["port"],old.get("user",""))!=(row["host"],row["port"],row["user"]):
                    raise ValueError("主机或账号变更，请重新输入密码")
                row["id"]=sid or uuid.uuid4().hex
                if p in ("ftp","ftps"):
                    row["tls"]=p=="ftps"
            file=self.legacy if p in ("ftp","ftps") else self.other
            rows=[r for r in self._read(file) if r["id"]!=sid]
            if not delete:
                rows.append(row)
            self.write(file,json.dumps(rows,ensure_ascii=False).encode())
        summary=self.summary()
        if not delete:
            summary["saved_id"]=row["id"]
        return summary


def absolute(row, folder):
    return posixpath.join(row["directory"],relative(folder)).rstrip("/") or "/"


def bounded(items):
    start=time.monotonic()
    for index,item in enumerate(items):
        if index>=LIMIT or time.monotonic()-start>12:
            raise RuntimeError("目录项目过多或响应超时，请缩小根目录")
        yield item


class FTP:
    def __init__(self,row):
        self.c=ftplib.FTP_TLS(context=ssl.create_default_context()) if row["protocol"]=="ftps" else ftplib.FTP()
        try:
            self.c.connect(row["host"],row["port"],timeout=TIMEOUT)
            self.c.login(row.get("user") or "anonymous",row.get("password",""))
            if row["protocol"]=="ftps":
                self.c.prot_p()
        except BaseException:
            self.close()
            raise

    def close(self):
        self.c.close()

    def directories(self,path,all_names=False):
        self.c.cwd(path)
        dirs=[]
        # ftplib.mlsd() buffers the entire listing internally; stream MLSD instead.
        machine=True
        try:
            channel=self.c.transfercmd("MLSD")
        except ftplib.error_perm as e:
            if str(e)[:3] not in ("500","501","502","504"):
                raise
            # Some NAS/older FTP daemons implement only LIST. Only accept
            # well-known directory records: never follow symbolic links.
            channel=self.c.transfercmd("LIST")
            machine=False
        with channel as sock:
            with sock.makefile("rb") as stream:
                for raw in bounded(iter(lambda:stream.readline(8193),b"")):
                    if len(raw)>8192:
                        raise ValueError("目录响应行超长")
                    line=raw.rstrip(b"\r\n").decode(self.c.encoding)
                    if machine:
                        facts,sep,name=line.partition(" ")
                        if sep and ("type=dir" in facts.lower().split(";") or
                                    all_names and not any(x in facts.lower().split(";") for x in ("type=cdir","type=pdir"))):
                            dirs.append(name)
                    elif re.match(r"^"+(r"[dl-]" if all_names else "d")+r"[rwxstST-]{9}[+@.]?\s",line):
                        fields=line.split(None,8)
                        if len(fields)==9:
                            dirs.append(fields[8].split(" -> ",1)[0] if line.startswith("l") else fields[8])
                    else:
                        win=re.match(r"^\d{2}[-/]\d{2}[-/]\d{2,4}\s+\d{1,2}:\d{2}(?:AM|PM)?\s+"+(r"(?:<DIR>|\d+)" if all_names else "<DIR>")+r"\s+(.+)$",line,re.I)
                        if win:
                            dirs.append(win.group(1))
            if isinstance(sock,ssl.SSLSocket):
                sock.unwrap()
        self.c.voidresp()
        return dirs

    def start(self,path):
        self.c.cwd(path)
        # RFC 959 RNTO may replace existing files. An exclusively created
        # per-send directory avoids collisions with existing photos.
        name="DigiBack-"+uuid.uuid4().hex
        self.c.mkd(name)
        self.c.cwd(name)
        return name

    def mkdir(self,path):
        self.c.mkd(path)

    def put(self,folder,name,stream,length):
        tmp=".digiback-"+uuid.uuid4().hex+".part"
        try:
            self.c.storbinary("STOR "+tmp,stream,262144)
            self.c.rename(tmp,name)
        except BaseException:
            with contextlib.suppress(Exception):
                self.c.delete(tmp)
            raise


class SFTP:
    def __init__(self,r):
        import paramiko
        self.s=paramiko.SSHClient()
        pin=r.get("host_key","").rstrip("=")
        if pin:
            class Pin(paramiko.MissingHostKeyPolicy):
                def missing_host_key(_,client,hostname,key):
                    actual="SHA256:"+base64.b64encode(hashlib.sha256(key.asbytes()).digest()).decode().rstrip("=")
                    if not hmac.compare_digest(actual,pin):
                        raise ValueError("SFTP 主机指纹不匹配")
            self.s.set_missing_host_key_policy(Pin())
        else:
            if Path("/etc/ssh/ssh_known_hosts").exists():
                self.s.load_system_host_keys("/etc/ssh/ssh_known_hosts")
            self.s.load_system_host_keys()
        try:
            self.s.connect(r["host"],port=r["port"],username=r["user"],password=r.get("password") or None,
                           allow_agent=False,look_for_keys=False,timeout=TIMEOUT,auth_timeout=TIMEOUT,banner_timeout=TIMEOUT)
            self.c=self.s.open_sftp()
            self.c.get_channel().settimeout(TIMEOUT)
        except BaseException:
            self.s.close()
            raise

    def close(self):
        self.s.close()

    def directories(self,path):
        return [e.filename for e in bounded(self.c.listdir_iter(path,read_aheads=1)) if e.st_mode is not None and stat.S_ISDIR(e.st_mode)]

    def names(self,path):
        return [e.filename for e in bounded(self.c.listdir_iter(path,read_aheads=1))]

    def mkdir(self,path):
        self.c.mkdir(path)

    def put(self,folder,name,stream,length):
        target=posixpath.join(folder,name)
        temp=posixpath.join(folder,".digiback-"+uuid.uuid4().hex+".part")
        out=self.c.open(temp,"wx")
        try:
            with out:
                copy(stream,out)
            self.c.rename(temp,target)  # SFTP standard rename, NOT posix_rename
        except BaseException:
            with contextlib.suppress(Exception):
                self.c.remove(temp)
            raise


class SendMeter:
    """Count payload handed to the transport, never confuse this with a publish receipt."""
    def __init__(self,total,emit,clock=time.monotonic):
        self.total=total
        self.sent=self.last_sent=0
        self.emit=emit
        self.clock=clock
        self.last=clock()
        self.rate=0.0

    def advance(self,n=0,force=False):
        self.sent+=n
        now=self.clock()
        dt=now-self.last
        if not self.emit or (not force and dt<0.16):
            return
        if dt>=0.08:
            sample=(self.sent-self.last_sent)/dt
            self.rate=sample if not self.rate else self.rate+(sample-self.rate)*min(1.,dt/0.6)
            self.last,self.last_sent=now,self.sent
        self.emit({"event":"transfer","sent_bytes":self.sent,"total_bytes":self.total,
                   "bytes_per_second":round(self.rate)})


class SizedReader:
    def __init__(self,stream,length,advance=None):
        self.advance=advance
        self.pending=0
        self.stream=stream
        self.left=length

    def read(self,n=-1):
        # All four adapters write/send the previous block before asking for another.
        # Counting here excludes the block on which a socket write failed.
        if self.pending and self.advance:
            self.advance(self.pending)
        self.pending=0
        chunk=self.stream.read(min(self.left+1,262144 if n<0 else n))
        if len(chunk)>self.left or (not chunk and self.left):
            raise ValueError("照片传输期间大小发生变化，未发布")
        self.pending=len(chunk)
        self.left-=len(chunk)
        return chunk


def copy(src,dest):
    while True:
        chunk=src.read(262144)
        if not chunk:
            break
        dest.write(chunk)


def smb_disk_shares(pipe):
    """MS-SRVS 3.1.4.8 NetrShareEnum level 1, over the authenticated SMB IPC pipe.
    Read-only enumeration. Restrict replies, offsets and call IDs before consuming
    any server-supplied lengths; never follow servers or links in returned names.
    """
    import struct
    def bad():
        raise ValueError("无法读取 SMB 共享列表，可在挂载目录指定 /共享名")
    def exact(n):
        out=bytearray()
        while len(out)<n:
            piece=pipe.read(n-len(out))
            if not piece: bad()
            out.extend(piece)
        return bytes(out)
    def call(typ,call_id,body):
        frame=struct.pack("<BBBB4sHHI",5,0,typ,3,b"\x10\x00\x00\x00",16+len(body),0,call_id)+body
        if pipe.write(frame)!=len(frame): bad()
        expected=12 if typ==11 else 2
        chunks=bytearray()
        for i in range(128):
            v,minor,kind,flags,drep,size,auth,cid=struct.unpack("<BBBB4sHHI",exact(16))
            if (v,minor,kind,drep,auth,cid)!=(5,0,expected,b"\x10\x00\x00\x00",0,call_id) or size<16 or bool(flags&1)!=(i==0):bad()
            part=exact(size-16)
            if kind==2:
                if len(part)<8 or struct.unpack_from("<H",part,4)[0]!=0:bad()
                part=part[8:]
            chunks.extend(part)
            if len(chunks)>1024*1024:bad()
            if flags&2:return bytes(chunks)
        bad()
    def syntax(value,major,minor):
        return uuid.UUID(value).bytes_le+struct.pack("<HH",major,minor)
    ndr=syntax("8a885d04-1ceb-11c9-9fe8-08002b104860",2,0)
    srv=syntax("4b324fc8-1670-01d3-1278-5a47bf6ee188",3,0)
    ack=call(11,1,struct.pack("<HHIB3xHBB",4280,4280,0,1,0,1,0)+srv+ndr)
    if len(ack)<10:bad()
    k=(10+struct.unpack_from("<H",ack,8)[0]+3)&~3
    if len(ack)<k+28 or ack[k]!=1 or ack[k+4:k+8]!=bytes(4) or ack[k+8:k+28]!=ndr:bad()
    def page(buf):
        index=0
        def u32():
            nonlocal index
            if index+4>len(buf):bad()
            n=struct.unpack_from("<I",buf,index)[0];index+=4
            return n
        def string():
            nonlocal index
            maximum,offset,count=u32(),u32(),u32()
            if offset or count>maximum or count<1 or count>65536 or index+count*2>len(buf):bad()
            raw=buf[index:index+count*2];index=(index+count*2+3)&~3
            if raw[-2:]!=bytes(2):bad()
            return raw[:-2].decode("utf-16-le")
        if (u32(),u32())!=(1,1) or not u32():bad()
        count,arr=u32(),u32()
        if count>LIMIT or (count and not arr) or (arr and u32()!=count):bad()
        items=[(u32(),u32(),u32()) for _ in range(count)]
        names=[]
        for name,stype,comment in items:
            value=string() if name else ""
            if comment:string()
            if (stype & 255)==0 and value and not value.endswith("$") and not any(c in value for c in ':*?"<>|'):
                try: names.append(leaf(value))
                except ValueError: pass
        u32() # TotalEntries is advisory, never an allocation size.
        resume=u32() and u32()
        status=u32()
        if index!=len(buf) or status not in (0,234):bad()
        return names,resume,status
    result=[];resume=0
    for n in range(32):
        # ServerName NULL; SHARE_ENUM_STRUCT(level=1, empty container); resume handle.
        req=struct.pack("<9I",0,1,1,0x20000,0,0,32768,0x20004,resume)
        names,nxt,status=page(call(0,n+2,struct.pack("<IHH",len(req),0,15)+req))
        result.extend(names)
        if len(result)>LIMIT:bad()
        if not status:return result
        if nxt==resume or not nxt:bad()
        resume=nxt
    bad()


class SMB:
    def __init__(self,r):
        import smbclient
        self.s=smbclient
        self.host=r["host"]
        self.namespace=not r.get("share")
        self.root=chr(92)*2+self.host+(chr(92)+leaf(r["share"]) if not self.namespace else "")
        self.cache={}
        self.opts=dict(port=r["port"],connection_cache=self.cache,connection_timeout=TIMEOUT)
        self.s.register_session(r["host"],username=r.get("user") or None,password=r.get("password") or None,**self.opts)

    def close(self):
        self.s.reset_connection_cache(connection_cache=self.cache,fail_on_error=False)

    def path(self,p):
        for part in p.strip("/").split("/"):
            if part and (any(c in part for c in ':*?"<>|') or part.endswith((" ","."))):
                raise ValueError("该名称不适用于 SMB")
        return self.root+p.replace("/","\\")

    def directories(self,path):
        if self.namespace and path=="/":
            pipe=self.root+chr(92)+"IPC$"+chr(92)+"srvsvc"
            try:
                with self.s.open_file(pipe,"r+b",buffering=0,file_type="pipe",share_access="rw",**self.opts) as stream:
                    return smb_disk_shares(stream)
            except Exception as error:
                raise ValueError("不能枚举 SMB 共享，请检查权限或将挂载目录设为 /共享名") from error
        return [e.name for e in bounded(self.s.scandir(self.path(path),**self.opts)) if e.is_dir(follow_symlinks=False)]

    def names(self,path):
        return [e.name for e in bounded(self.s.scandir(self.path(path),**self.opts))]

    def mkdir(self,path):
        self.s.mkdir(self.path(path),**self.opts)

    def put(self,folder,name,stream,length):
        temp=self.path(posixpath.join(folder,".digiback-"+uuid.uuid4().hex+".part"))
        target=self.path(posixpath.join(folder,name))
        out=self.s.open_file(temp,"xb",**self.opts)
        try:
            with out:
                copy(stream,out)
            self.s.rename(temp,target,**self.opts)
        except BaseException:
            with contextlib.suppress(Exception):
                self.s.remove(temp,**self.opts)
            raise


class DavStatus(ValueError):
    def __init__(self,status,message):
        super().__init__(message)
        self.status=status


class DAV:
    def __init__(self,r):
        self.host=r["host"]
        self.port=r["port"]
        self.context=ssl.create_default_context()
        self.reuse=None
        self.auth="Basic "+base64.b64encode((r.get("user","")+":"+r.get("password","")).encode()).decode()
        self.authority=("["+self.host+"]" if ":" in self.host else self.host)+":"+str(self.port)

    def start_reuse(self):
        self.reuse=http.client.HTTPSConnection(self.host,self.port,timeout=TIMEOUT,context=self.context)
        self.reuse.connect()

    def close(self):
        if self.reuse:
            self.reuse.close()

    def req(self,method,path,headers=None,body=None,expected=(200,),read=False,headers_only=False):
        c=self.reuse or http.client.HTTPSConnection(self.host,self.port,timeout=TIMEOUT,context=self.context)
        try:
            c.request(method,quote(path,safe="/"),body=body,headers={"Authorization":self.auth,**(headers or {})})
            res=c.getresponse()
            if res.status not in expected:
                if res.status==401:
                    raise DavStatus(res.status,"服务器拒绝认证，请检查账号和密码")
                if res.status==403:
                    raise DavStatus(res.status,"服务器拒绝访问，请检查目录权限")
                if res.status in (409,412):
                    raise DavStatus(res.status,"目标已存在或目录已变化，不会覆盖")
                raise DavStatus(res.status,"WebDAV 请求未完成（HTTP %d）"%res.status)
            if headers_only:
                if self.reuse:c.close();self.reuse=None
                return dict((k.lower(),v) for k,v in res.getheaders())
            if type(read) is int:
                payload=res.read(read+1)
                if len(payload)>read:
                    raise ValueError("探测响应超长")
                return payload
            if read:
                payload=res.read(MAX_XML+1)
                if len(payload)>MAX_XML or b"<!DOCTYPE" in payload.upper() or b"<!ENTITY" in payload.upper():
                    raise ValueError("目录响应不受支持或过大")
                return payload
            if self.reuse and res.read(1025):
                c.close()
        except BaseException:
            c.close()
            raise
        finally:
            if not self.reuse:
                c.close()

    def directories(self,path,all_names=False,files_only=False):
        root=path.rstrip("/")+"/"
        payload=self.req("PROPFIND",root,{"Depth":"1","Content-Type":"application/xml"},
                  b'<propfind xmlns="DAV:"><prop><resourcetype/></prop></propfind>',(207,),True)
        tree=ET.fromstring(payload)
        if tree.tag!="{DAV:}multistatus":
            raise ValueError("不是有效的 WebDAV 目录响应")
        found=[]
        root_ok=False
        for item in bounded(tree.findall("{DAV:}response")):
            href=urlsplit(item.findtext("{DAV:}href") or "")
            if not href.path or href.username is not None or href.password is not None or href.query or href.fragment or (href.scheme and not href.netloc):
                continue
            if href.netloc and (href.scheme.lower()!="https" or href.hostname!=self.host or (href.port or 443)!=self.port):
                continue
            pathpart=unquote(href.path,errors="strict").rstrip("/")
            if not pathpart and href.path.startswith("/"):
                pass
            elif not pathpart.startswith("/"):
                pathpart=root+pathpart
            if pathpart!=root.rstrip("/") and posixpath.dirname(pathpart)!=root.rstrip("/") and not (root=="/" and posixpath.dirname(pathpart)=="/"):
                continue
            for prop in item.findall("{DAV:}propstat"):
                status_line=(prop.findtext("{DAV:}status") or "").split()
                if len(status_line)>1 and status_line[1]=="200":
                    directory=prop.find("{DAV:}prop/{DAV:}resourcetype/{DAV:}collection") is not None
                    if pathpart==root.rstrip("/"):
                        root_ok=directory
                    elif pathpart and ((all_names and (not files_only or not directory)) or (directory and not files_only)):
                        found.append(posixpath.basename(pathpart))
                    break
        if not root_ok:
            raise ValueError("根目录不存在、不是目录或服务器拒绝访问")
        return found

    def mkdir(self,path):
        self.req("MKCOL",path,expected=(201,))

    def can_lock(self,path):
        return "2" in {x.strip() for x in self.req("OPTIONS",path,headers_only=True).get("dav","").split(",")}

    def etag(self,path):
        value=self.req("HEAD",path,headers_only=True).get("etag","")
        return value if re.fullmatch(r'"[!#-~]{1,512}"',value) else ""

    def approval(self,path,etag):
        return hashlib.sha256((self.authority+"\n"+path+"\n"+etag).encode()).hexdigest()

    def put(self,folder,name,stream,length,approved=None):
        temp=posixpath.join(folder,".digiback-"+uuid.uuid4().hex+".part")
        target=posixpath.join(folder,name)
        token=None
        if approved is not None:
            etag=self.etag(target)
            if not etag or not hmac.compare_digest(self.approval(target,etag),approved):
                raise ValueError("目标文件已变化，不会覆盖")
        try:
            self.req("PUT",temp,{"If-None-Match":"*","Content-Length":str(length)},stream,(201,))
        except Exception as error:
            if isinstance(error,DavStatus) and error.status in (401,403,409,412):
                raise
            with contextlib.suppress(Exception):
                self.req("DELETE",temp,expected=(200,204))
            raise
        try:
            destination="https://"+self.authority+quote(target,safe="/")
            if approved is None:
                self.req("MOVE",temp,{"Destination":destination,"Overwrite":"F"},expected=(201,))
            else:
                lockbody=b'<lockinfo xmlns="DAV:"><lockscope><exclusive/></lockscope><locktype><write/></locktype></lockinfo>'
                raw_token=self.req("LOCK",target,{"If-Match":etag,"Depth":"0","Timeout":"Second-30",
                                "Content-Type":"application/xml"},lockbody,(200,),headers_only=True).get("lock-token","")
                if not re.fullmatch(r'<(?:opaquelocktoken:|urn:uuid:)[-A-Za-z0-9._~:]{1,512}>',raw_token):
                    raise ValueError("服务器未返回有效排他锁，不会覆盖")
                token=raw_token
                if self.etag(target)!=etag:
                    raise ValueError("目标文件已变化，不会覆盖")
                self.req("MOVE",temp,{"Destination":destination,"Overwrite":"T",
                         "If":f"<{destination}> ({token} [{etag}])"},expected=(204,))
        except BaseException:
            with contextlib.suppress(Exception):
                self.req("DELETE",temp,expected=(200,204))
            raise
        finally:
            if token:
                with contextlib.suppress(Exception):
                    self.req("UNLOCK",target,{"Lock-Token":token},expected=(204,))


@contextlib.contextmanager
def connection(row):
    r={**row,**clean({**row,"name":"Existing storage"})}
    p=r["protocol"]
    if not supported(p):
        raise ValueError("设备未安装该协议所需组件")
    try:
        with contextlib.closing({"ftp":FTP,"ftps":FTP,"sftp":SFTP,"webdav":DAV,"smb":SMB}[p](r)) as client:
            yield client
    except ssl.SSLCertVerificationError:
        raise ValueError("证书校验失败，请检查主机名、证书和设备时间") from None
    except ValueError:
        raise
    except ftplib.error_perm as error:
        if str(error)[:3] in ("530","532"):
            raise ValueError("服务器拒绝认证，请检查账号和密码") from None
        raise ValueError("服务器拒绝访问，请检查目录权限") from None
    except (TimeoutError,socket.timeout):
        raise ValueError("远程存储响应超时") from None
    except PermissionError:
        raise ValueError("远程存储拒绝访问，请检查认证及目录权限") from None
    except FileNotFoundError:
        raise ValueError("远程目录不存在，请重新选择") from None
    except FileExistsError:
        raise ValueError("远程已存在同名文件，不会覆盖") from None
    except Exception as error:
        if error.__class__.__name__ in ("AuthenticationException","BadAuthenticationType","PasswordRequiredException","LogonFailure"):
            raise ValueError("远程服务器认证失败") from None
        if error.__class__.__name__=="BadHostKeyException":
            raise ValueError("SFTP 主机指纹不匹配") from None
        # Some protocol libraries put a credential-bearing URL into exception text.
        raise ValueError("远程存储操作失败，请检查网络、认证、主机指纹、目录权限或同名文件") from None


def checked_folder(client,row,folder):
    # Only descend through actual directory entries returned by this server.
    # Raw traversal/slashes are rejected earlier. Remote ACLs remain authoritative
    # for server-side bind mounts and for changes made by another NAS client.
    current=row["directory"]
    for component in (folder.split("/") if folder else []):
        if component not in client.directories(current):
            raise ValueError("远程文件夹已移动、不可访问或不是目录，请重新选择")
        current=posixpath.join(current,component)
    return current


def mkdir(profiles,data):
    row=profiles.get(data.get("server"))
    folder=relative(data.get("folder",""))
    name=leaf(data.get("name"))
    if not name.strip() or len(name.encode("utf-8"))>255:
        raise ValueError("文件夹名称为空或过长")
    if row.get("protocol")=="smb" and (any(c in name for c in ':*?"<>|') or name.endswith((" ","."))):
        raise ValueError("该文件夹名称不适用于 SMB")
    if row.get("protocol")=="smb" and not row.get("share") and not folder:
        raise ValueError("请先选择 SMB 共享，服务器根目录不可写入")
    with connection(row) as client:
        parent=checked_folder(client,row,folder)
        client.mkdir(posixpath.join(parent,name))
    return {"folder":posixpath.join(folder,name)}


def browse(profiles,data):
    row=profiles.get(data.get("server"))
    folder=relative(data.get("folder",""))
    dirs=[]
    with connection(row) as client:
        for name in client.directories(checked_folder(client,row,folder)):
            try:
                leaf(name)
            except ValueError:
                continue
            dirs.append(name)
    return {"namespace_root":row["protocol"]=="smb" and not row.get("share") and not folder,"folder":folder,"folders":[{"name":n,"path":posixpath.join(folder,n)} for n in sorted(set(dirs),key=lambda n:(n.casefold(),n))]}


REPLACE_UNAVAILABLE="此连接无法确认原文件未变化并安全原子替换，请选择保留副本。"


def destination_names(client,path):
    names=client.directories(path,all_names=True) if isinstance(client,(FTP,DAV)) else client.names(path)
    # NFC/casefold is conservative on case-sensitive servers and protects
    # case-insensitive filesystems from overwriting differently cased names.
    return {name_key(n) for n in names if n not in (".","..")}


def name_key(name):
    import unicodedata
    return unicodedata.normalize("NFC",name).casefold()


def destination_conflicts(profiles,data,names):
    row=profiles.get(data.get("server"))
    folder=relative(data.get("folder",""))
    if row["protocol"]=="smb" and not row.get("share") and not folder:
        raise ValueError("请先选择 SMB 共享，服务器根目录不能保存文件")
    with connection(row) as client:
        path=checked_folder(client,row,folder)
        occupied=destination_names(client,path)
        mode="batch" if isinstance(client,FTP) else "direct"
        conflicts=[{"name":n} for n in dict.fromkeys(leaf(x) for x in names) if name_key(n) in occupied]
        can_replace=False
        if 0<len(conflicts)<=32 and isinstance(client,DAV):
            try:
                started=time.monotonic()
                can_replace=client.can_lock(path)
                if can_replace:
                    files=set(client.directories(path,all_names=True,files_only=True))
                    for conflict in conflicts:
                        if conflict["name"] not in files:
                            can_replace=False
                            break
                        if time.monotonic()-started>3:
                            can_replace=False
                            break
                        target=posixpath.join(path,conflict["name"])
                        tag=client.etag(target)
                        if not tag:
                            can_replace=False
                            break
                        conflict["token"]=client.approval(target,tag)
            except (OSError,ValueError,http.client.HTTPException):
                can_replace=False
    return {"conflicts":conflicts,"can_replace":can_replace,
            "replace_reason":"" if can_replace else REPLACE_UNAVAILABLE,"destination_mode":mode}


def copy_name(name,occupied):
    stem,extension=posixpath.splitext(name)
    for n in range(1,LIMIT+1):
        suffix=f"副本{n}"+extension
        available=255-len(suffix.encode("utf-8"))
        if available<1:break
        prefix=stem.encode("utf-8")[:available].decode("utf-8","ignore")
        candidate=prefix+suffix
        if name_key(candidate) not in occupied:return candidate
    raise ValueError("无法生成不重名的副本名称")


def send(profiles,data,entries,emit=None):
    row=profiles.get(data.get("server"))
    folder=relative(data.get("folder",""))
    path=absolute(row,folder)
    count=0
    if row.get("protocol")=="smb" and not row.get("share") and not folder:
        return {"error":"请先选择 SMB 共享，服务器根目录不能保存文件","files":0,"folder":folder}
    try:
        with connection(row) as client:
            path=checked_folder(client,row,folder)
            policy=data.get("conflict_policy")
            approvals={}
            if policy=="replace":
                if not isinstance(client,DAV) or not client.can_lock(path):
                    raise ValueError(REPLACE_UNAVAILABLE)
                rows=data.get("approved_conflicts")
                if not isinstance(rows,list) or not rows or len(rows)>LIMIT:
                    raise ValueError("请重新确认要替换的文件")
                files=set(client.directories(path,all_names=True,files_only=True))
                for item in rows:
                    if not isinstance(item,dict) or not re.fullmatch(r"[a-f0-9]{64}",str(item.get("token",""))):
                        raise ValueError("请重新确认要替换的文件")
                    name=leaf(item.get("name"))
                    if name not in files:raise ValueError("目标已变化或不是普通文件，不会覆盖")
                    if name in approvals:raise ValueError("批准列表包含重复文件")
                    approvals[name]=item["token"]
            if policy not in (None,"","copy","replace"):
                raise ValueError("无效的重名处理选项")
            occupied=destination_names(client,path) if policy=="copy" else set()
            if isinstance(client,FTP):
                folder=posixpath.join(folder,client.start(path))
            entries=list(entries)
            if not set(approvals).issubset({name for name,_,_ in entries}):
                raise ValueError("批准列表与发送文件不符")
            reserved=occupied|{name_key(name) for name,_,_ in entries}
            meter=SendMeter(sum(length for _,length,_ in entries),emit)
            meter.advance(force=True)
            for name,length,opener in entries:
                leaf(name)
                if name_key(name) in occupied:
                    if policy!="copy":raise ValueError("有同名照片，不会覆盖")
                    name=copy_name(name,reserved)
                occupied.add(name_key(name))
                reserved.add(name_key(name))
                with opener() as source:
                    reader=SizedReader(source,length,meter.advance)
                    if name in approvals:client.put(path,name,reader,length,approved=approvals.pop(name))
                    else:client.put(path,name,reader,length)
                    # A transport may consume exactly Content-Length without an EOF read.
                    if reader.left:
                        raise ValueError("传输长度不完整")
                    if reader.pending:
                        meter.advance(reader.pending)
                meter.advance(force=count+1==len(entries))
                count+=1
    except ValueError as error:
        return {"error":str(error),"files":count,"folder":folder}
    return {"files":count,"folder":folder}


def probe(profiles,data):
    """One disposable helper process per profile; no directory enumeration."""
    import signal
    import io

    def expire(*_):
        raise TimeoutError("probe deadline")

    timers=signal.getitimer(signal.ITIMER_REAL)
    previous=signal.signal(signal.SIGALRM,expire)
    state={"status":"red","message":"远程存储不可用，请检查网络和服务器地址"}
    created=False
    cleanup=None
    connected=False
    try:
        signal.setitimer(signal.ITIMER_REAL,3.0)
        row=profiles.get(data.get("server"))
        if not supported(row["protocol"]):
            return {"status":"red","message":"设备缺少该协议所需组件"}
        payload=os.urandom(24)
        marker=".digiback-probe-"+uuid.uuid4().hex
        folder=absolute(row,"")
        path=posixpath.join(folder,marker)
        with connection(row) as client:
            if isinstance(client,DAV):
                client.start_reuse()
            connected=True
            state={"status":"yellow","message":"服务器可达，但读写验证失败或超时"}
            if isinstance(client,SMB) and client.namespace:
                state={"status":"yellow","message":"不能枚举共享，请检查权限或指定 /共享名"}
                shares=client.directories("/")
                return {"status":"green" if shares else "yellow","browse_only":bool(shares),
                        "message":"可浏览共享；选定具体目录后才能写入" if shares else "未发现可浏览的磁盘共享"}
            try:
                if isinstance(client,FTP):
                    c=client.c
                    c.cwd(folder)
                    name=marker+".probe"
                    # FTP lacks exclusive STOR. A newly created directory is
                    # ours; do not touch any existing files in the configured root.
                    try:
                        c.mkd(name)
                    except (OSError,EOFError):
                        state={"status":"yellow","message":"无法确认探测目录是否创建，可能有残留","residue":True}
                        raise
                    created=True
                    def remove():
                        try:
                            c.delete(name+"/check")
                        except ftplib.error_perm:
                            pass
                        c.rmd(name)
                    cleanup=remove
                    c.storbinary("STOR "+name+"/check",io.BytesIO(payload))
                    result=bytearray()
                    def sink(chunk):
                        result.extend(chunk)
                        if len(result)>len(payload):
                            raise ValueError("unexpected probe reply length")
                    c.retrbinary("RETR "+name+"/check",sink,blocksize=64)
                elif isinstance(client,DAV):
                    cleanup=lambda: client.req("DELETE",path,expected=(200,204))
                    try:
                        client.req("PUT",path,{"If-None-Match":"*","Content-Length":str(len(payload))},payload,(201,))
                        created=True
                    except ssl.SSLCertVerificationError:
                        state={"status":"red","message":"服务器身份无法验证，请检查证书或主机指纹"}
                        raise
                    except DavStatus as e:
                        # Do not touch an existing object that denied our PUT.
                        if e.status==401:
                            state={"status":"yellow","message":"服务器拒绝认证，请检查账号和密码"}
                        elif e.status>=500:
                            state={"status":"yellow","message":"无法确认探测文件是否创建，可能有残留","residue":True}
                        else:
                            state={"status":"yellow","message":"服务器拒绝写入，请检查目录权限"}
                        raise
                    except Exception:
                        state={"status":"yellow","message":"无法确认探测文件是否创建，可能有残留","residue":True}
                        raise
                    result=client.req("GET",path,expected=(200,),read=64)
                else:
                    if isinstance(client,SMB):
                        path=client.path(path)
                        open_file=lambda mode: client.s.open_file(path,mode,**client.opts)
                        cleanup=lambda: client.s.remove(path,**client.opts)
                        write_mode,read_mode="xb","rb"
                    else:
                        open_file=lambda mode: client.c.open(path,mode)
                        cleanup=lambda: client.c.remove(path)
                        write_mode,read_mode="wx","r"
                    try:
                        out=open_file(write_mode)
                    except (TimeoutError,ConnectionError,EOFError):
                        state={"status":"yellow","message":"无法确认探测文件是否创建，可能有残留","residue":True}
                        raise
                    created=True
                    with out:
                        out.write(payload)
                    with open_file(read_mode) as stream:
                        result=stream.read(64)
                if result==payload:
                    state={"status":"green","message":"读写正常"}
            finally:
                if created and cleanup:
                    signal.setitimer(signal.ITIMER_REAL,1.5)
                    try:
                        cleanup()
                    except Exception:
                        state={"status":"yellow","message":"探测文件未能确认清理，请检查删除权限","residue":True}
                    signal.setitimer(signal.ITIMER_REAL,0.5)
    except Exception as exc:
        if connected:
            pass
        elif isinstance(exc,ValueError):
            reason=str(exc)
            if "证书" in reason or "指纹" in reason:
                state={"status":"red","message":"服务器身份无法验证，请检查证书或主机指纹"}
            elif "拒绝" in reason or ("认证" in reason and "检查网络" not in reason):
                state={"status":"yellow","message":"服务器可达，但拒绝认证或访问"}
    finally:
        signal.setitimer(signal.ITIMER_REAL,0)
        signal.signal(signal.SIGALRM,previous)
        signal.setitimer(signal.ITIMER_REAL,*timers)
    return state
