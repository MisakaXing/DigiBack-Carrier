#!/usr/bin/env python3
"""Independent Python Linux cdev H25 ISO50 diagnostic. No Rust/C capture bridge.

Uses ctypes only for UAPI data layouts and addresses; fcntl.ioctl, mmap and
select perform I/O. A separately compiled read-only C program verifies the ABI.
Capture is finite, external shutter only, no software-trigger or retry/rearm.
"""
import argparse
import array
import ctypes as C
import fcntl
import hashlib
import json
import mmap
import os
from pathlib import Path
import select
import signal
import struct
import sys
import time

U32, U64, I32 = C.c_uint32, C.c_uint64, C.c_int32


def layout(name, fields):
    return type(name, (C.Structure,), {'_fields_': fields})


GetInfo = layout('get_info', [('version', U32), ('rom_length', U32), ('rom', U64),
    ('bus_reset', U64), ('bus_reset_closure', U64), ('card', U32)])
Request = layout('send_request', [('tcode', U32), ('length', U32), ('offset', U64),
    ('closure', U64), ('data', U64), ('generation', U32)])
Context = layout('create_iso_context', [('type', U32), ('header_size', U32),
    ('channel', U32), ('speed', U32), ('closure', U64), ('handle', U32)])
Queue = layout('queue_iso', [('packets', U64), ('data', U64), ('size', U32), ('handle', U32)])
Start = layout('start_iso', [('cycle', I32), ('sync', U32), ('tags', U32), ('handle', U32)])
Stop = layout('stop_iso', [('handle', U32)])
Resource = layout('allocate_iso_resource', [('closure', U64), ('channels', U64),
    ('bandwidth', U32), ('handle', U32)])
Reset = layout('event_bus_reset', [('closure', U64), ('type', U32), ('node_id', U32),
    ('local_node_id', U32), ('bm_node_id', U32), ('irm_node_id', U32),
    ('root_node_id', U32), ('generation', U32)])
Response = layout('event_response', [('closure', U64), ('type', U32), ('rcode', U32), ('length', U32), ('data', U32 * 0)])
Interrupt = layout('event_iso_interrupt', [('closure', U64), ('type', U32), ('cycle', U32), ('header_length', U32), ('header', U32 * 0)])
ResourceEvent = layout('event_iso_resource', [('closure', U64), ('type', U32), ('handle', U32), ('channel', I32), ('bandwidth', I32)])
STRUCTS = [GetInfo, Request, Context, Queue, Start, Stop, Resource, Reset, Response, Interrupt, ResourceEvent]
BY_NAME = {t.__name__: t for t in STRUCTS}
RX_COOKIE, RESOURCE_COOKIE = 0x5059525800000001, 0x5059524553000001


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def validate_abi(abi):
    require(sys.byteorder == 'little' and C.sizeof(C.c_void_p) == 8, 'requires 64-bit little-endian host')
    require(abi['pointer_bytes'] == 8, 'target pointer ABI mismatch')
    for name, fields in abi['structs'].items():
        require(C.sizeof(BY_NAME[name]) == fields['size'], f'ABI size mismatch: {name}')
    for name, offset in abi['offsets'].items():
        t, field = name.split('.')
        require(getattr(BY_NAME[t], field).offset == offset, f'ABI offset mismatch: {name}')


def crc16(words):
    crc = 0
    for word in words:
        for shift in range(28, -1, -4):
            t = ((crc >> 12) ^ (word >> shift)) & 15
            crc = ((crc << 4) ^ (t << 12) ^ (t << 5) ^ t) & 65535
    return crc


def parse_rom(words):
    require(5 <= len(words) <= 1024 and words[1] == 0x31333934, 'invalid ROM size/bus signature')
    n = (words[0] >> 16) & 255
    require(4 <= n < len(words) and crc16(words[1:n+1]) == words[0] & 65535, 'invalid bus ROM CRC')
    units, serials = [], []

    def block(at):
        require(0 <= at < len(words), 'ROM pointer outside buffer')
        size = words[at] >> 16
        require(at + 1 + size <= len(words), 'truncated ROM block')
        data = words[at+1:at+1+size]
        require(crc16(data) == words[at] & 65535, 'ROM block CRC mismatch')
        return data

    def directory(at, stack=()):
        require(at not in stack and len(stack) < 16, 'cyclic/excessive ROM directory')
        entries = []
        previous = None
        for i, word in enumerate(block(at), at+1):
            key, value = word >> 24, word & 0xffffff
            entry = {'key': key, 'value': value}
            if key >> 6 >= 2:
                relative = value if value < 0x800000 else value - 0x1000000
                target = i + relative
                if key >> 6 == 3:
                    child = directory(target, stack+(at,))
                    entry['directory'] = child
                    if key == 0xd1:
                        units.append(child)
                else:
                    data = block(target)
                    if key == 0x81 and previous == 0x8d:
                        require(len(data) >= 2 and data[:2] == [0, 0], 'unsupported serial descriptor')
                        serials.append(b''.join(struct.pack('>I', x) for x in data[2:]).rstrip(b'\0 ').decode('ascii'))
            entries.append(entry)
            previous = key
        return entries

    directory((words[0] >> 24) + 1)
    known = [u for u in units if any(e['key'] == 0x12 and e['value'] == 0xe058 for e in u)]
    require(len(known) == 1 and len(set(serials)) == 1, 'ambiguous Phase One unit/serial')
    unit = known[0]
    models = [e['value'] for e in unit if e['key'] == 0x13]
    require(len(models) == 1, 'ambiguous model')
    nested = [e['directory'] for e in unit if e['key'] == 0xfe]
    require(len(nested) <= 1, 'ambiguous CSR directory')
    bases = {}
    for key, name in [(0x78, 'TSCSR'), (0x79, 'ISCSR'), (0x7a, 'CSCSR')]:
        values = [e['value'] for e in (nested[0] if nested else unit) if e['key'] == key]
        require(len(values) == 1, f'missing/ambiguous {name}')
        bases[name] = 0xfffff0000000 + 4*values[0]
    return {'guid': f'{words[3]:08x}{words[4]:08x}', 'serial': serials[0], 'model_id': models[0], 'bases': bases}


def iso_headers(event, channel, first, slots):
    require(len(event) >= 20, 'short ISO event')
    cookie, kind, cycle, length = struct.unpack_from('<QIII', event)
    require(cookie == RX_COOKIE and kind == 3, 'ISO event closure/type mismatch')
    require(length % 8 == 0 and length <= len(event)-20, 'truncated ISO header array')
    require(first + length//8 <= slots, 'DMA completion exceeds queued slots')
    rows = []
    for offset in range(20, 20+length, 8):
        header, stamp = struct.unpack_from('>II', event, offset)
        require(header >> 16 <= 4096 and (header >> 8) & 63 == channel and (header >> 4) & 15 == 10, 'ISO header length/channel/tcode mismatch')
        rows.append((first+len(rows), header >> 16, header, stamp))
    return rows


class Capture:
    def __init__(self, args):
        self.args = args
        self.out = args.output
        self.out.mkdir(parents=True, exist_ok=False)
        self.logfile = (self.out/'events.jsonl').open('x')
        self.fd = self.rx = -1
        self.dma = None
        self.context = None
        self.running = self.enabled = False
        self.saved = []
        self.valid = True
        self.generation = None
        self.request_id = 100
        self.abi = json.loads(args.abi.read_text())
        validate_abi(self.abi)
        self.report = {'language': 'Python', 'capture_backend': 'direct-linux-cdev', 'rust_called': False, 'existing_c_bridge_called': False, 'complete': False, 'cleanup_ok': False, 'error': None}

    def log(self, event, **data):
        row = {'event': event, 'monotonic': time.monotonic(), **data}
        self.logfile.write(json.dumps(row)+'\n'); self.logfile.flush()
        print(json.dumps(row), flush=True)

    def ioctl(self, fd, obj):
        number = self.abi['structs'][type(obj).__name__]['ioctl']
        buf = bytearray(bytes(obj))
        rc = fcntl.ioctl(fd, number, buf, True)
        C.memmove(C.addressof(obj), bytes(buf), len(buf))
        return rc

    def info(self, fd, with_rom=False):
        reset = Reset()
        rom = (U32*1024)()
        info = GetInfo(version=5, rom_length=C.sizeof(rom) if with_rom else 0,
            rom=C.addressof(rom) if with_rom else 0, bus_reset=C.addressof(reset), bus_reset_closure=1)
        self.ioctl(fd, info)
        require(info.version >= 5, 'cdev API too old')
        if self.generation is not None and reset.generation != self.generation:
            self.valid = False
            raise RuntimeError(f'bus generation changed: {self.generation}->{reset.generation}')
        if with_rom:
            require(20 <= info.rom_length <= C.sizeof(rom) and info.rom_length % 4 == 0, 'ROM length out of range')
        return reset, list(rom[:info.rom_length//4]) if with_rom else None

    def check(self):
        require(self.valid, 'bus identity invalid; stale writes prohibited')
        try:
            self.info(self.fd)
        except BaseException:
            self.valid = False
            raise

    def event(self, fd, seconds):
        ready, _, _ = select.select([fd], [], [], max(0, seconds))
        if not ready:
            return None
        data = os.read(fd, 65536)
        require(len(data) >= 12, 'truncated cdev event')
        kind = struct.unpack_from('<I', data, 8)[0]
        if kind == 0:
            require(len(data) >= C.sizeof(Reset), 'short bus reset')
            self.check()
            reset = Reset.from_buffer_copy(data[:C.sizeof(Reset)])
            if reset.generation != self.generation:
                self.valid = False
                raise RuntimeError('bus reset event changed generation')
            return None
        return kind, data

    def transact(self, address, value=None):
        self.check()
        require(address % 4 == 0 and 0 <= address < 1 << 48, 'invalid CSR address')
        self.request_id += 1
        wire = C.create_string_buffer(struct.pack('>I', value), 4) if value is not None else None
        req = Request(tcode=0 if wire is not None else 4, length=4, offset=address,
            closure=self.request_id, data=C.addressof(wire) if wire is not None else 0, generation=self.generation)
        self.ioctl(self.fd, req)
        deadline = time.monotonic()+3
        while time.monotonic() < deadline:
            result = self.event(self.fd, deadline-time.monotonic())
            if result is None:
                continue
            kind, data = result
            require(kind == 1 and len(data) >= 20, 'unexpected CSR event')
            cookie, _, rcode, length = struct.unpack_from('<QIII', data)
            if cookie != self.request_id:
                continue
            if rcode == 0x12:
                self.valid = False
            require(rcode == 0 and length <= len(data)-20, f'CSR rcode/length failure {rcode:#x} at {address:#x}')
            require(length == (0 if value is not None else 4), 'CSR response size mismatch')
            answer = struct.unpack_from('>I', data, 20)[0] if value is None else None
            self.log('csr_write' if value is not None else 'csr_read', address=hex(address), value=value if value is not None else answer)
            return answer
        raise TimeoutError(f'CSR response timeout at {address:#x}')

    def write_verified(self, address, value, save=False):
        if save:
            self.saved.append((address, self.transact(address)))
        self.transact(address, value)
        require(self.transact(address) == value, 'CSR write readback mismatch')

    def open(self):
        self.fd = os.open(self.args.device, os.O_RDWR | os.O_NONBLOCK | os.O_CLOEXEC)
        fcntl.flock(self.fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        reset, words = self.info(self.fd, True)
        self.generation = reset.generation
        identity = parse_rom(words)
        require(identity['guid'] == self.args.guid and identity['serial'] == self.args.serial and identity['model_id'] == 0x50, 'H25 exact identity mismatch')
        self.cs, self.isc, self.ts = [identity['bases'][n] for n in ['CSCSR', 'ISCSR', 'TSCSR']]
        self.report.update(identity=identity, generation=self.generation, kernel=os.uname().release,
            boot_id=Path('/proc/sys/kernel/random/boot_id').read_text().strip())
        (self.out/'rom.json').write_text(json.dumps(words))
        self.log('identity_verified', **identity, generation=self.generation)
        caps = {hex(o): self.transact(self.cs+o) for o in [4, 8, 0x30, 0x38, 0x44, 0x48, 0x6c]}
        self.cap44 = caps['0x44']
        require(caps['0x4'] & 65535 == 4134 and caps['0x8'] & 65535 == 5488 and caps['0x38'] == 0x4000, 'H25 live geometry mismatch')
        require(caps['0x30'] & 65535 == 50 and self.cap44 == 0x1b82b6ff and caps['0x48'] == 1 and caps['0x6c'] == 0x02001000, 'H25 capability profile mismatch')
        require(self.transact(self.ts+8) == 0, 'transfer active: another receiver or incomplete cleanup')
        self.report['capabilities'] = caps

    def prepare(self):
        self.counter_before = self.transact(self.cs+0x60)
        for offset, low in [(0x104, 1), (0x108, 0), (0x10c, 4133), (0x110, 0), (0x114, 5487), (0x200, 0)]:
            if offset == 0x200 and not self.cap44 & (1 << 8):
                continue
            old = self.transact(self.isc+offset)
            self.write_verified(self.isc+offset, 0 if offset == 0x200 else old & 0xffff0000 | low, save=True)
        self.refresh()
        self.log('first_frame_delay', seconds=5)
        time.sleep(5)
        self.refresh()

    def refresh(self):
        mode = self.transact(self.isc+0x208)
        require(mode == 0, 'only normal mode is implemented in this isolated test')
        self.write_verified(self.isc+0x208, 0)
        gain = self.transact(self.isc+0x12c)
        require(gain & 65535 <= 1, 'unknown gain state')
        if not any(a == self.isc+0x12c for a, _ in self.saved):
            self.saved.append((self.isc+0x12c, gain))
        self.write_verified(self.isc+0x12c, gain & 0xffff0000)

    def start_rx(self):
        self.slots, self.completed, self.images, self.sensor_bytes = 11345, 0, 0, 0
        self.rx = os.open(self.args.device, os.O_RDWR | os.O_NONBLOCK | os.O_CLOEXEC)
        self.info(self.rx)
        resource = Resource(closure=RESOURCE_COOKIE, channels=0xffffffffffffffff, bandwidth=4915)
        self.ioctl(self.rx, resource)
        end = time.monotonic()+5
        while True:
            require(time.monotonic() < end, 'IRM allocation timed out')
            result = self.event(self.rx, end-time.monotonic())
            if result is None:
                continue
            kind, data = result
            require(kind == 4 and len(data) >= 24, 'unexpected IRM event')
            ev = ResourceEvent.from_buffer_copy(data[:24])
            require(ev.closure == RESOURCE_COOKIE and ev.handle == resource.handle and 0 <= ev.channel <= 63 and ev.bandwidth == 4915, 'IRM allocation failed')
            self.channel = ev.channel
            break
        self.context = Context(type=1, header_size=8, channel=self.channel, closure=RX_COOKIE)
        self.ioctl(self.rx, self.context)
        self.dma = mmap.mmap(self.rx, self.slots*4096, flags=mmap.MAP_SHARED, prot=mmap.PROT_READ | mmap.PROT_WRITE)
        for offset in range(0, len(self.dma), 1 << 20):
            self.dma[offset:min(offset+(1 << 20), len(self.dma))] = b'\xa5'*min(1 << 20, len(self.dma)-offset)
        descriptors = (U32*self.slots)(*(4096 | (8 << 24) | ((1 << 16) if (i+1) % 128 == 0 or i+512 >= self.slots else 0) for i in range(self.slots)))
        view = C.c_ubyte.from_buffer(self.dma)
        address = C.addressof(view)
        del view
        queue = Queue(packets=C.addressof(descriptors), data=address, size=C.sizeof(descriptors), handle=self.context.handle)
        end = time.monotonic()+5
        while queue.size:
            before = queue.size
            self.ioctl(self.rx, queue)
            require(queue.size <= before and queue.size % 4 == 0, 'invalid partial queue remainder')
            require(time.monotonic() < end, 'DMA queue stalled')
            if queue.size == before:
                time.sleep(.02)
        self.ioctl(self.rx, Start(cycle=-1, tags=15, handle=self.context.handle))
        self.running = True
        self.log('host_rx_ready', slots=self.slots, channel=self.channel, bandwidth=4915, sentinel='a5')

    def enable(self):
        self.saved_ts = [(self.ts, self.transact(self.ts)), (self.ts+4, self.transact(self.ts+4))]
        self.write_verified(self.ts, self.saved_ts[0][1] & 0xffff0000 | 4096)
        self.write_verified(self.ts+4, self.channel | 2 << 16)
        self.enabled = True
        self.write_verified(self.ts+8, 1)
        require(self.transact(self.ts+0x18) in [0, 0x10, 0x20, 0x30, 0x40], 'unexpected pre-stream state')
        self.transact(self.ts+0x10, 0x81000000)
        require(self.transact(self.ts+0x14) == 0, 'H25 BeginTransfer rejected')
        require(self.transact(self.ts+0x18) in [0, 0x10, 0x20, 0x30, 0x40], 'unexpected post-stream state')
        self.log('armed', iso=50, timeout_seconds=self.args.timeout, rust_process=False, c_bridge=False)

    def receive(self, empty=False):
        deadline = time.monotonic() + (2 if empty else self.args.timeout)
        first_data = None
        expected = 4134*5488*2
        wire_hash, sensor_hash = hashlib.sha256(), hashlib.sha256()
        nonzero = transport_bytes = 0
        with (self.out/'iso-full.bin').open('xb') as wire, (self.out/'sensor-u16le.bin').open('xb') as sensor, (self.out/'packets.jsonl').open('x') as packets:
            while self.sensor_bytes < expected:
                self.check()  # Cached topology only, no extra camera CSR while armed.
                if time.monotonic() >= deadline:
                    if empty:
                        require(self.completed == 0, 'unexpected payload in camera-disabled empty queue')
                        for offset in range(0, len(self.dma), 1 << 20):
                            size = min(1 << 20, len(self.dma)-offset)
                            require(self.dma[offset:offset+size] == b'\xa5'*size, 'empty DMA sentinel changed')
                        self.report['empty_queue_passed'] = True
                        return
                    raise TimeoutError('photo wait/transfer timed out')
                result = self.event(self.rx, min(.1, deadline-time.monotonic()))
                if result is None:
                    continue
                kind, data = result
                require(kind == 3, f'unexpected receive event {kind}')
                rows = iso_headers(data, self.channel, self.completed, self.slots)
                for slot, length, header, stamp in rows:
                    self.completed += 1
                    payload = self.dma[slot*4096:slot*4096+length]
                    wire.write(payload); wire_hash.update(payload); transport_bytes += length
                    packets.write(json.dumps([slot, length, header, stamp])+'\n')
                    if not length:
                        continue
                    require(length >= 4, 'short H25 private header')
                    private = int.from_bytes(payload[:4], 'big')
                    if private >> 24 != 0x40:
                        continue
                    require(private & 0xffffff == self.images+1, 'missing/out-of-order H25 private sequence')
                    require(length == 4096 or length-4 >= expected-self.sensor_bytes, 'short nonfinal image packet')
                    if first_data is None:
                        first_data = time.monotonic()
                        deadline = first_data+15
                    usable = payload[4:4+min(length-4, expected-self.sensor_bytes)]
                    values = array.array('H'); values.frombytes(usable); values.byteswap()
                    little = values.tobytes()
                    sensor.write(little); sensor_hash.update(little)
                    nonzero += len(little)-little.count(0)
                    self.sensor_bytes += len(little); self.images += 1
                    if self.sensor_bytes >= expected:
                        break
                wire.flush(); sensor.flush(); packets.flush()
                self.report.update(packets=self.completed, image_packets=self.images,
                    transport_bytes=transport_bytes, sensor_bytes=self.sensor_bytes,
                    nonzero_sensor_bytes=nonzero, wire_sha256=wire_hash.hexdigest(),
                    sensor_sha256=sensor_hash.hexdigest())
            for target in (wire, sensor, packets):
                target.flush(); os.fsync(target.fileno())
        end = time.monotonic()+10
        while self.transact(self.ts+0x18) != 0x30:
            require(time.monotonic() < end, 'H25 completion state timed out')
            time.sleep(.01)
        after = self.transact(self.cs+0x60)
        self.report.update(complete=True, counter_before=self.counter_before, counter_after=after,
            new_exposure=after != self.counter_before, packets=self.completed, image_packets=self.images,
            transport_bytes=transport_bytes, sensor_bytes=self.sensor_bytes, nonzero_sensor_bytes=nonzero,
            all_zero=nonzero == 0, wire_sha256=wire_hash.hexdigest(), sensor_sha256=sensor_hash.hexdigest())
        self.log('frame_received', **self.report)

    def cleanup(self):
        errors = []
        stopped = not self.enabled
        if self.enabled:
            try:
                self.transact(self.ts+8, 0)
                time.sleep(.1)
                require(self.transact(self.ts+8) == 0, 'disable readback mismatch')
                stopped = True
                self.log('transfer_disabled', settle_ms=100)
            except BaseException as exc:
                errors.append(str(exc))
        if self.rx >= 0:
            try:
                if self.running:
                    self.ioctl(self.rx, Stop(handle=self.context.handle))
            except BaseException as exc:
                errors.append(str(exc))
            finally:
                os.close(self.rx); self.rx = -1
        if self.dma is not None:
            self.dma.close(); self.dma = None
        if stopped and self.valid:
            restores = getattr(self, 'saved_ts', []) + self.saved
            for address, value in reversed(restores):
                try:
                    self.write_verified(address, value)
                except BaseException as exc:
                    errors.append(str(exc))
                    break
        self.report.update(cleanup_ok=not errors, cleanup_errors=errors)
        if self.fd >= 0:
            os.close(self.fd); self.fd = -1
        (self.out/'result.json').write_text(json.dumps(self.report, indent=2)+'\n')
        self.log('finished', **self.report)
        self.logfile.close()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('mode', choices=['probe', 'empty', 'capture'])
    p.add_argument('--abi', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--device', default='/dev/fw1')
    p.add_argument('--guid', required=True)
    p.add_argument('--serial', required=True)
    p.add_argument('--timeout', type=int, default=1800)
    args = p.parse_args()
    require(1 <= args.timeout <= 1800, 'timeout outside 1..1800')
    def interrupted(*_):
        raise KeyboardInterrupt('capture cancelled')
    signal.signal(signal.SIGTERM, interrupted)
    cap = Capture(args)
    try:
        cap.open()
        if args.mode == 'capture':
            cap.prepare(); cap.start_rx(); cap.enable(); cap.receive()
        elif args.mode == 'empty':
            cap.start_rx(); cap.receive(empty=True)
    except BaseException as exc:
        cap.report['error'] = repr(exc)
    finally:
        cap.cleanup()
    return 0 if cap.report['error'] is None and cap.report['cleanup_ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
