#!/usr/bin/env python3
"""Prepare an independent payload-only collector; never generates fake packets.

Reuses the retained bounded MC stop/flush/drain scaffold, with a different,
explicitly checked private kernel contract. Production sources remain intact.
"""
from pathlib import Path
import hashlib

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'artifacts/ts1f-single-fill'
OUT.mkdir(exist_ok=True, parents=True)
BASE_SHA = 'b26c19f44849011f7016be5eab66f3dd0423bfee814742b277a897c82a854899'
assert hashlib.sha256((ROOT/'native/firewire.c').read_bytes()).hexdigest() == BASE_SHA

# This retained generator has no device access and writes only its named output.
template = ROOT/'artifacts/ts1f-mc-diagnostic/generate_candidate.py'
text = template.read_text()
assert 'BASE_SHA=' in text and "ROOT/'artifacts/ts1f-mc-diagnostic/firewire.c'" in text
text = text.replace('f0d72de556fd67ddff7b08c1188e90ea4fd9b4d9ee3bcf57193de18d6d3fd898', BASE_SHA)
text = text.replace("ROOT/'artifacts/ts1f-mc-diagnostic/", "ROOT/'artifacts/ts1f-single-fill/")
exec(compile(text, str(template), 'exec'), {'__file__': str(template)})
s = (OUT/'firewire.c').read_text()

def change(old, new):
    global s
    assert s.count(old) == 1, f'Anchor mismatch: {old[:100]}'
    s = s.replace(old, new)

change('#include "mc_diagnostic.h"', '#include "scbf_diagnostic.h"')
s = s.replace('PHASEONE_MC_DIAGNOSTIC_DIR', 'PHASEONE_SCBF_DIAGNOSTIC_DIR')
change('''        if (stride!=2048 || slots!=6277 || speed!=1)
            return fail(f,"MC diagnostic requires exactly 2048x6277 at S200(enum1)");''', '''        if (!((stride==2048 && slots==6277 && speed==1) ||
              (stride==4096 && slots==11345 && speed==2)))
            return fail(f,"SCBF diagnostic supports only the checked LP/H25 receive geometries");
        if (scbf_check_kernel(f->error,sizeof f->error)<0) return -1;''')
change('''        if (!f->mc) return -1;
        bytes=MC_CAPACITY;''', '''        if (!f->mc) return -1;
        f->mc->expected_payload_bytes = stride==2048 ? 3120U*2060U*2U : (slots-256U)*stride;
        bytes=stride==2048 ? 16U*1024U*1024U : MC_CAPACITY;
        f->mc->capacity_bytes=(uint32_t)bytes;''')
change('uint32_t descriptor_count=f->mc?MC_CAPACITY/MC_CHUNK:slots;',
       'uint32_t descriptor_count=f->mc?(uint32_t)(f->dma_bytes/MC_CHUNK):slots;')
change('''        struct fw_cdev_set_iso_channels channels={.channels=UINT64_MAX,.handle=context.handle};''',
       '''        struct fw_cdev_set_iso_channels channels={.channels=UINT64_C(1)<<f->channel,.handle=context.handle};''')
s = s.replace('MC SET_ISO_CHANNELS all channels (exclusive receiver required)',
              'SCBF SET_ISO_CHANNELS exactly the IRM allocated channel')
s = s.replace('MC diagnostic:', 'SCBF diagnostic:').replace('MC diagnostic ', 'SCBF diagnostic ')
(OUT/'firewire.c').write_text(s)

# Keep the tested finite cleanup scaffold, but never parse payload bytes as
# FireWire ISO headers. The SCBF hardware mode deliberately strips those.
h = (ROOT/'artifacts/ts1f-mc-diagnostic/mc_diagnostic.h').read_text()
h = h.replace('P1_MC_DIAGNOSTIC_H', 'P1_SCBF_DIAGNOSTIC_H')
h = h.replace('/* Finite, receive-only MC evidence collector. Never produces P1Packet data. */',
              '/* Private payload-only SCBF collector. No ISO headers or fabricated P1Packets. */')
h = h.replace('#define MC_CAPACITY (16U * 1024U * 1024U)', '#define MC_CAPACITY (64U * 1024U * 1024U)')
h = h.replace('int dir_fd, raw_fd, report_fd;', 'int dir_fd, raw_fd, report_fd;\n    uint32_t expected_payload_bytes,capacity_bytes;')
h = h.replace('"mc-gen%u-pid%ld-ms%lld"', '"scbf-gen%u-pid%ld-ms%lld"')
h = h.replace('%s.packets.jsonl', '%s.progress.jsonl')
h = h.replace('m->generation,m->expected_channel,MC_CAPACITY,',
              'm->generation,m->expected_channel,m->capacity_bytes,')
start = h.index('/* Validate progress before accessing DMA.')
end = h.index('static int mc_deadline(', start)
h = h[:start] + r'''/* Only cdev-completed bytes have been synchronized by the kernel.
 * A partially written raw prefix is latched permanently: never append it twice.
 * No packet lengths/channel/ISO timestamps are available in this private mode. */
static int mc_accept(MCDiag *m, const uint8_t *dma, size_t capacity,
                     uint32_t completed, int64_t now) {
    if (completed<m->completed || completed>capacity || (completed&3))
        return mc_error(m,"Invalid SCBF completed offset");
    m->kernel_completed_bytes_seen=completed;
    if (m->raw_write_failed) return mc_error(m,"SCBF raw write previously failed");
    if (now<0 || now<m->started_ms)
        return mc_error(m,"Invalid SCBF observation clock");
    if (completed==m->completed) return 0;
    if (mc_write_all(m,dma+m->completed,completed-m->completed)<0) {
        mc_reason(m,"raw_write_failure");return mc_error(m,"SCBF raw append failed");
    }
    if (m->first_data_ms<0) m->first_data_ms=now;
    m->completed=completed;
    if (m->packet_file &&
        (fprintf(m->packet_file,"{\"completed_bytes\":%u,\"observed_ms\":%lld}\n",
                 completed,(long long)now)<0 || fflush(m->packet_file)!=0))
        return mc_error(m,"SCBF progress log write failed");
    if (m->expected_payload_bytes && completed>=m->expected_payload_bytes)
        mc_reason(m,"expected_payload_lower_bound_reached");
    else if (completed==capacity) mc_reason(m,"finite_buffer_capacity");
    return 0;
}
''' + h[end:]
# The layout name and unavailable fields are explicit in every summary.
h = h.replace('''    fputs(",\\\"channel_counts\\\":",out);''', '''    fprintf(out,",\\\"layout\\\":\\\"p1-scbf-payload-v1\\\",\\\"packet_boundaries_observed\\\":false,"
                "\\\"hardware_iso_headers_available\\\":false,\\\"actual_channel_observed\\\":false,"
                "\\\"expected_payload_lower_bound\\\":%u",m->expected_payload_bytes);
    fputs(",\\\"channel_counts\\\":",out);''')
# Guard against accidentally retaining the headerful MC parser or omitting ABI.
assert 'uint32_t size=((len+3)' not in h and 'hardware_iso_headers_available' in h
abi = r'''
#ifndef SCBF_SYSFS_BASE
#define SCBF_SYSFS_BASE "/sys/module/firewire_ohci/parameters"
#endif
static int scbf_read_token(const char *name, char *out, size_t capacity) {
    char path[512];
    if (snprintf(path,sizeof path,"%s/%s",SCBF_SYSFS_BASE,name)>=(int)sizeof path) return -1;
    FILE *f=fopen(path,"r");
    if (!f) return -1;
    int ok=fgets(out,(int)capacity,f)!=NULL;
    if (fclose(f)!=0) ok=0;
    if (!ok) return -1;
    out[strcspn(out,"\r\n")]=0;
    return 0;
}
static int scbf_check_kernel(char *error, size_t capacity) {
    char mode[16],version[64];
    if (scbf_read_token("scbf",mode,sizeof mode)<0 ||
        scbf_read_token("scbf_abi",version,sizeof version)<0 ||
        strcmp(mode,"Y")!=0 || strcmp(version,"p1-scbf-payload-v1")!=0) {
        snprintf(error,capacity,"SCBF requires matching private module ABI p1-scbf-payload-v1 and scbf=Y");
        return -1;
    }
    return 0;
}
'''
h = h.replace('typedef struct {', abi+'\ntypedef struct {',1)
# The old parser used this helper; keep the SCBF header warning-clean.
start=h.index('static uint32_t mc_le32(')
end=h.index('static int mc_error(',start)
h=h[:start]+h[end:]
(OUT/'scbf_diagnostic.h').write_text(h)
assert hashlib.sha256((ROOT/'native/firewire.c').read_bytes()).hexdigest() == BASE_SHA
for path in (OUT/'firewire.c',OUT/'scbf_diagnostic.h'):
    print(hashlib.sha256(path.read_bytes()).hexdigest(),path)
print('Prepared collector only. No production source edits, target access or deployment.')
