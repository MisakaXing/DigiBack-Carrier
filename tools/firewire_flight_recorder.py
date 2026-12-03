#!/usr/bin/env python3
"""Bounded, independent FireWire trace ring; snapshot when the target disappears.
No camera CSR writes, resets, driver rebinds or power control are performed.
"""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import time

EVENTS = ('bus_reset_schedule','bus_reset_initiate','bus_reset_handle','self_id_sequence',
          'async_request_outbound_initiate','async_request_outbound_complete',
          'async_response_inbound','async_request_inbound',
          'isoc_inbound_single_start','isoc_inbound_single_stop')


def utc():
    return datetime.now(timezone.utc).isoformat()


def nodes(guid):
    found=[]
    for p in Path('/sys/bus/firewire/devices').glob('fw*'):
        try:
            if (p/'guid').read_text().strip().lower().removeprefix('0x') == guid:
                found.append(p.name)
        except OSError:
            pass
    return sorted(found)


def tail_copy(src, dst, limit=262144):
    try:
        with Path(src).open('rb') as f:
            
            try:f.seek(0, os.SEEK_END);f.seek(max(0,f.tell()-limit))
            except OSError:f.seek(0)
            data=f.read(limit)
        Path(dst).write_bytes(data)
    except OSError as e:
        Path(dst).write_text(str(e))


def enable_available_events(trace, enabled):
    # At boot this service can precede firewire-core's tracepoint registration.
    # Enable newly registered events without clearing already collected history.
    for event in EVENTS:
        control=trace/'events/firewire'/event/'enable'
        if control not in enabled and control.exists():
            control.write_text('1')
            enabled.append(control)


def main():
    p=argparse.ArgumentParser();p.add_argument('--guid',required=True);p.add_argument('--output',required=True)
    a=p.parse_args();guid=a.guid.lower().removeprefix('0x')
    if len(guid)!=16 or any(c not in '0123456789abcdef' for c in guid):p.error('GUID must be 16 hex digits')
    out=Path(a.output);out.mkdir(parents=True,exist_ok=True)
    trace=Path('/sys/kernel/tracing/instances/phaseone-flight-recorder')
    trace.mkdir(exist_ok=True)
    (trace/'tracing_on').write_text('0');(trace/'buffer_size_kb').write_text('512')
    enabled=[]
    enable_available_events(trace, enabled)
    (trace/'trace').write_text('');(trace/'tracing_on').write_text('1')
    stopping=False
    def stop(*_):
        nonlocal stopping
        stopping=True
    signal.signal(signal.SIGTERM,stop);signal.signal(signal.SIGINT,stop)
    seen=nodes(guid);online=bool(seen);missing=0
    def log(event,**values):
        record={'utc':utc(),'monotonic':time.monotonic(),'event':event,**values}
        with (out/'events.jsonl').open('a') as f:f.write(json.dumps(record)+'\n');f.flush()
        print(json.dumps(record),flush=True)
    def state():
        tmp=out/'state.next';tmp.write_text(json.dumps({'utc':utc(),'target_guid':guid,'online':online,'nodes':seen,'trace_instance':str(trace),'events':len(enabled)}));os.replace(tmp,out/'state.json')
    log('recorder_started',online=online,nodes=seen,events=len(enabled));state()
    try:
        while not stopping:
            previous_events=len(enabled)
            enable_available_events(trace, enabled)
            if len(enabled)!=previous_events:
                log('trace_events_available',events=len(enabled))
            seen=nodes(guid)
            if seen:
                missing=0
                if not online:
                    online=True;log('back_online',nodes=seen)
            elif online:
                missing+=1
                if missing>=2:
                    online=False
                    stamp=datetime.now(timezone.utc).strftime('%Y%m%d-%H%M%S-%f')
                    dest=out/stamp;dest.mkdir();(trace/'tracing_on').write_text('0')
                    try:
                        (dest/'firewire.trace').write_text((trace/'trace').read_text())
                        for name,path in [('interrupts','/proc/interrupts'),('memory','/proc/meminfo')]:tail_copy(path,dest/(name+'.txt'))
                        for name,cmd in [('kernel',['dmesg','-T']),('processes',['ps','-eLo','pid,tid,stat,wchan:32,comm'])]:
                            try:r=subprocess.run(cmd,capture_output=True,text=True,timeout=5);(dest/(name+'.txt')).write_text((r.stdout+r.stderr)[-262144:])
                            except Exception as e:(dest/(name+'.txt')).write_text(str(e))
                        base=Path('/root/phaseone-arm-20261024/evidence/continuous')
                        for name in ['service.stdout','service.stderr']:tail_copy(base/name,dest/name)
                        frames=sorted(Path('/root/Pictures/PhaseOne').glob('continuous-*/frame-*/capture.json'),key=lambda x:x.stat().st_mtime,reverse=True)[:2]
                        for n,f in enumerate(frames):
                            for name in ['capture.json','restore.jsonl','meta.json']:
                                source=f.parent/name
                                if source.exists():shutil.copy2(source,dest/('frame%d-'%n+name))
                            for name in ['session.json','session-restore.jsonl']:
                                source=f.parent.parent/name
                                if source.exists():shutil.copy2(source,dest/('frame%d-'%n+name))
                        (dest/'incident.json').write_text(json.dumps({'utc':utc(),'guid':guid,'event':'target_disappeared','source_frames':[str(f.parent) for f in frames]},indent=2))
                    finally:
                        (trace/'trace').write_text('');(trace/'tracing_on').write_text('1')
                    log('target_disappeared',snapshot=str(dest))
            state();time.sleep(1)
    finally:
        (trace/'tracing_on').write_text('0')
        for control in enabled:control.write_text('0')
        log('recorder_stopped')


if __name__=='__main__':main()
