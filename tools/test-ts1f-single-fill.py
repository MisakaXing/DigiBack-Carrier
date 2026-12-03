#!/usr/bin/env python3
"""Host-only mocks and extracted real kernel functions. No devices/target access."""
import json
import os
from pathlib import Path
import platform
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT/'artifacts/ts1f-single-fill'
BUILD = OUT/'host-tests'
BUILD.mkdir(exist_ok=True)
LOG = []

def run(args):
    p = subprocess.run([str(x) for x in args], cwd=ROOT, text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    LOG.append('$ '+' '.join(str(x) for x in args)+'\n'+p.stdout)
    (OUT/'host-test-results.log').write_text('\n'.join(LOG))
    if p.returncode:
        print(p.stdout)
        raise SystemExit(p.returncode)
    return p.stdout

cc = os.environ.get('CC','clang')
flags = ['-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-omit-frame-pointer']
if platform.system() == 'Darwin':
    flags += ['-D_DARWIN_C_SOURCE']
flags += ['-I',ROOT/'native/test-headers','-I',ROOT/'evidence']
sysfs = Path(tempfile.mkdtemp(prefix='phaseone-scbf-sysfs-'))
flags += ['-DSCBF_SYSFS_BASE="'+str(sysfs)+'"']
run([cc,*flags,'-c',OUT/'firewire.c','-o',BUILD/'firewire-host.o'])

# Reuse existing error-injection tests; replace the old header parser cases.
t = (ROOT/'artifacts/ts1f-mc-diagnostic/test_mc.c').read_text()
t = t.replace('#include "firewire.c"','#include "../firewire.c"')
t = t.replace('PHASEONE_MC_DIAGNOSTIC_DIR','PHASEONE_SCBF_DIAGNOSTIC_DIR')
t = t.replace('static unsigned created, set_channels, starts, queue_calls, queued, flushes;',
              'static unsigned created, set_channels, starts, queue_calls, queued, flushes;\nstatic unsigned expected_mc_chunks=512;')
t = t.replace('mode_mc?512U:6277U','mode_mc?expected_mc_chunks:6277U')
t = t.replace('a->channels==UINT64_MAX&&a->handle==0','a->channels==(UINT64_C(1)<<5)&&a->handle==0')
t = t.replace('assert(f.dma_bytes==MC_CAPACITY&&set_channels==1',
              'assert(f.dma_bytes==16U*1024U*1024U&&set_channels==1')
t = t.replace('m->dir_fd=m->raw_fd=m->report_fd=-1;',
              'm->dir_fd=m->report_fd=-1;m->raw_fd=open("/dev/null",O_WRONLY);assert(m->raw_fd>=0);')
t = t.replace('f.mc->packets==1&&f.mc->last_trailer==0xaabbccdd',
              'f.mc->completed==16&&f.mc->packets==0&&f.mc->last_trailer==0')
start=t.index('static void parser_and_events(void) {')
end=t.index('static void evidence_files(',start)
t=t[:start]+r'''static void kernel_contract(void) {
    char path[512],error[256];
    assert(scbf_check_kernel(error,sizeof error)<0);
    snprintf(path,sizeof path,"%s/scbf",SCBF_SYSFS_BASE);
    FILE *f=fopen(path,"w");assert(f);fputs("N\n",f);fclose(f);
    snprintf(path,sizeof path,"%s/scbf_abi",SCBF_SYSFS_BASE);
    f=fopen(path,"w");assert(f);fputs("p1-scbf-payload-v1\n",f);fclose(f);
    assert(scbf_check_kernel(error,sizeof error)<0);
    snprintf(path,sizeof path,"%s/scbf",SCBF_SYSFS_BASE);
    f=fopen(path,"w");assert(f);fputs("Y\n",f);fclose(f);
    assert(scbf_check_kernel(error,sizeof error)==0);
    snprintf(path,sizeof path,"%s/scbf_abi",SCBF_SYSFS_BASE);
    f=fopen(path,"w");assert(f);fputs("old-headerful-layout\n",f);fclose(f);
    assert(scbf_check_kernel(error,sizeof error)<0);
    f=fopen(path,"w");assert(f);fputs("p1-scbf-payload-v1\n",f);fclose(f);
}
static void parser_and_events(void) {
    uint8_t bytes[128];memset(bytes,0xa3,sizeof bytes);
    MCDiag *m=fresh();m->expected_payload_bytes=16;
    assert(mc_accept(m,bytes,sizeof bytes,4,10)==0&&m->completed==4&&m->first_data_ms==10);
    assert(mc_accept(m,bytes,sizeof bytes,12,11)==0&&m->packets==0&&m->parsed==0);
    assert(mc_accept(m,bytes,sizeof bytes,16,12)==0&&m->terminal);
    assert(!strcmp(m->reason,"expected_payload_lower_bound_reached"));
    assert(mc_accept(m,bytes,sizeof bytes,16,13)==0&&m->raw_written_bytes==16);
    assert(mc_accept(m,bytes,sizeof bytes,12,14)<0&&m->completed==16);
    assert(mc_accept(m,bytes,sizeof bytes,132,14)<0&&m->completed==16);
    assert(mc_accept(m,bytes,sizeof bytes,21,14)<0&&m->completed==16);
    assert(m->packets==0&&m->parsed==0&&m->by_channel[5]==0);
    P1Fw f={.mc=m,.dma=bytes,.dma_bytes=sizeof bytes,.generation=7,.valid=1};
    struct fw_cdev_event_iso_interrupt_mc e={.closure=MC_COOKIE,.type=9,.completed=16};
    assert(receive_event(&f,&e,sizeof e)==0);
    e.closure=RX_COOKIE;assert(receive_event(&f,&e,sizeof e)<0);
    e.closure=MC_COOKIE;assert(receive_event(&f,&e,sizeof e-1)<0);
    f.mc=NULL;assert(receive_event(&f,&e,sizeof e)<0);
    f.mc=m;struct fw_cdev_event_iso_interrupt ppb={.closure=RX_COOKIE,.type=3};
    assert(receive_event(&f,&ppb,sizeof ppb)<0);
    struct fw_cdev_event_bus_reset reset={.type=0,.generation=8};
    assert(receive_event(&f,&reset,sizeof reset)<0&&!f.valid);mc_release(m);
    m=fresh();m->started_ms=10;assert(mc_deadline(m,1800009)==0);
    assert(mc_deadline(m,1800010)==1);mc_release(m);
    m=fresh();m->started_ms=10;m->first_data_ms=20;assert(mc_deadline(m,15019)==0);
    assert(mc_deadline(m,15020)==1);mc_release(m);
    m=fresh();assert(mc_deadline(m,-1)<0);mc_release(m);
}
''' +t[end:]
t=t.replace('parser_and_events();evidence_files(directory);','kernel_contract();parser_and_events();evidence_files(directory);')
t=t.replace('int main(void) {',r'''static void h25_geometry(const char *directory) {
    setenv("PHASEONE_SCBF_DIAGNOSTIC_DIR",directory,1);mode_mc=1;
    expected_mc_chunks=2048;queue_calls=queued=0;
    P1Fw f={.fd=-1,.rx_fd=-1,.async_fd=-1,.valid=1,.generation=7,.path="/dev/null"};
    uint32_t channel;
    assert(p1_fw_rx_start(&f,4096,11345,2,&channel)==0&&channel==5);
    assert(f.dma_bytes==64U*1024U*1024U&&f.mc->expected_payload_bytes==45420544U);
    injected_completed=make_packet(f.dma,5,6,3,10,0x11223344);mc_pending=1;
    P1Packet packet={0};uint8_t out[4096];
    assert(p1_fw_rx_next(&f,out,sizeof out,&packet,2)==0&&f.mc->completed==16&&f.completed==0);
    assert(p1_fw_rx_stop(&f)==0&&!f.mc&&!f.dma);
    expected_mc_chunks=512;unsetenv("PHASEONE_SCBF_DIAGNOSTIC_DIR");
}
int main(void) {''')
t=t.replace('write_and_start_failures(directory);','write_and_start_failures(directory);h25_geometry(directory);')
t=t.replace('PASS: MC partial framing, limits, reset, offset/closure checks, original trailer, wrong channel, O_EXCL, partial queue/flush, no Rust packets, ordinary mode isolated',
            'PASS: SCBF private ABI, opaque payload, partial offsets, reset, closure, O_EXCL, bounded queue/flush, no synthetic packets, PPB isolated')
(BUILD/'test_scbf.c').write_text(t)
run([cc,*flags,BUILD/'test_scbf.c','-o',BUILD/'test_scbf'])
output=run([BUILD/'test_scbf'])
directory=Path(next(s.split('=',1)[1] for s in output.splitlines() if s.startswith('EVIDENCE_DIR=')))
reports=[json.loads(p.read_text())|{'file':str(p)} for p in directory.glob('*.json')]
assert len(reports)==10
for x in reports:
    p=Path(x['file'])
    assert x['layout']=='p1-scbf-payload-v1' and x['diagnostic_only'] and not x['valid_photo']
    assert not x['packet_boundaries_observed'] and not x['hardware_iso_headers_available']
    assert not x['actual_channel_observed'] and x['complete_packets']==0 and x['rust_image_packets_returned']==0
    assert x['raw_written_bytes']==p.with_suffix('.raw').stat().st_size
    if x['reason']=='raw_write_failure':
        assert x['raw_written_bytes']==5 and x['kernel_completed_bytes_seen']==32
        assert x['collection_incomplete'] and not x['final_progress_collection_complete']
    elif x['reason']=='clock_error':
        assert x['stop_attempted'] and x['stop_success'] and x['collection_incomplete']
    else:
        assert x['completed_bytes']==x['raw_written_bytes']==16
        progress=[json.loads(s) for s in p.with_name(p.stem+'.progress.jsonl').read_text().splitlines()]
        assert progress[-1]['completed_bytes']==16
late=[x for x in reports if x['reason']=='local_generation_invalid_before_final_drain']
assert len(late)==5 and sum(x['final_progress_collection_complete'] for x in late)==1
assert sum(bool(x['final_flush_errno']) for x in late)==1
assert sum(bool(x['stop_errno']) for x in late)==1
assert sum(bool(x['final_io_errno']) for x in late)==1
assert sum(x['final_drain_limit_hit'] for x in late)==1
print(output.strip())
assert any(x['expected_payload_lower_bound']==45420544 and x['capacity_bytes']==64*1024*1024 for x in reports)
print('PASS: ten structured evidence files preserve synchronized payload, H25 geometry, partial-write failure and reset-time final drain')

# Existing PPB tests compile against the candidate with no SCBF environment.
for name in ['test_firewire','test_async_firewire','test_iso_queue','test_iso_completion_poll','test_local_generation','test_iso_reset_counts']:
    source=(ROOT/'native'/f'{name}.c').read_text().replace('#include "firewire.c"','#include "../firewire.c"')
    (BUILD/f'{name}.c').write_text(source)
    run([cc,*flags,BUILD/f'{name}.c','-o',BUILD/name])
    result=run([BUILD/name])
    print(result.strip())
(OUT/'host-verification.json').write_text(json.dumps({'scope':'host mocks only; no kernel module or physical DMA execution',
    'sanitizers':['undefined'],'structured_evidence_reports':10,'ppb_regression_programs':6,
    'address_sanitizer':'Host runtime failed to install interceptors before main; not claimed as passed. See asan-runtime-failure.log.',
    'evidence_directory':str(directory),'passed':True},indent=2)+'\n')
