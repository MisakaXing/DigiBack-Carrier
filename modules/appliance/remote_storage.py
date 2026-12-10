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
    if p == "smb":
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

    def directories(self,path):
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
                        if sep and "type=dir" in facts.lower().split(";"):
                            dirs.append(name)
                    elif re.match(r"^d[rwxstST-]{9}[+@.]?\s",line):
                        fields=line.split(None,8)
                        if len(fields)==9:
                            dirs.append(fields[8])
                    else:
                        win=re.match(r"^\d{2}[-/]\d{2}[-/]\d{2,4}\s+\d{1,2}:\d{2}(?:AM|PM)?\s+<DIR>\s+(.+)$",line,re.I)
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


class SizedReader:
    def __init__(self,stream,length):
        self.stream=stream
        self.left=length

    def read(self,n=-1):
        chunk=self.stream.read(min(self.left+1,262144 if n<0 else n))
        if len(chunk)>self.left or (not chunk and self.left):
            raise ValueError("照片传输期间大小发生变化，未发布")
        self.left-=len(chunk)
        return chunk


def copy(src,dest):
    while True:
        chunk=src.read(262144)
        if not chunk:
            break
        dest.write(chunk)


class SMB:
    def __init__(self,r):
        import smbclient
        self.s=smbclient
        self.root="\\\\"+r["host"]+"\\"+leaf(r["share"])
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
        return [e.name for e in bounded(self.s.scandir(self.path(path),**self.opts)) if e.is_dir(follow_symlinks=False)]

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

    def req(self,method,path,headers=None,body=None,expected=(200,),read=False):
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

    def directories(self,path):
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
                if len(status_line)>1 and status_line[1]=="200" and prop.find("{DAV:}prop/{DAV:}resourcetype/{DAV:}collection") is not None:
                    if pathpart==root.rstrip("/"):
                        root_ok=True
                    elif pathpart:
                        found.append(posixpath.basename(pathpart))
                    break
        if not root_ok:
            raise ValueError("根目录不存在、不是目录或服务器拒绝访问")
        return found

    def put(self,folder,name,stream,length):
        temp=posixpath.join(folder,".digiback-"+uuid.uuid4().hex+".part")
        # Do not delete on an explicit 412: that object is owned by someone else.
        try:
            self.req("PUT",temp,{"If-None-Match":"*","Content-Length":str(length)},stream,(201,))
        except Exception as error:
            if isinstance(error,DavStatus) and error.status in (401,403,409,412):
                raise
            with contextlib.suppress(Exception):
                self.req("DELETE",temp,expected=(200,204))
            raise
        try:
            self.req("MOVE",temp,{"Destination":"https://"+self.authority+quote(posixpath.join(folder,name),safe="/"),"Overwrite":"F"},expected=(201,))
        except BaseException:
            with contextlib.suppress(Exception):
                self.req("DELETE",temp,expected=(200,204))
            raise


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
    return {"folder":folder,"folders":[{"name":n,"path":posixpath.join(folder,n)} for n in sorted(set(dirs),key=lambda n:(n.casefold(),n))]}


def send(profiles,data,entries):
    row=profiles.get(data.get("server"))
    folder=relative(data.get("folder",""))
    path=absolute(row,folder)
    count=0
    try:
        with connection(row) as client:
            path=checked_folder(client,row,folder)
            if isinstance(client,FTP):
                folder=posixpath.join(folder,client.start(path))
            for name,length,opener in entries:
                leaf(name)
                with opener() as source:
                    client.put(path,name,SizedReader(source,length),length)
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
