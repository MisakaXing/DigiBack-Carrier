#!/usr/bin/env python3
"""Exercise the extracted STOP observer with ownership-enforcing DMA mocks."""
from pathlib import Path
import hashlib
import json
import re
import subprocess

root = Path(__file__).resolve().parents[1]
out = root/'artifacts/ts1f-payload-snapshot'
s = (out/'ohci.c').read_text()
start = s.index('static void rx_payload_stopped(')
end = s.index('\nstatic int ohci_stop_iso(', start)
function = s[start:end]
# Source-bound integration/lifetime checks, separate from mocked execution.
stop = s[end:s.index('\nstatic void ohci_free_iso_context(', end)]
assert stop.index('context_stop(') < stop.index('tasklet_kill(') < stop.index('rx_payload_stopped(')
free = s[s.index('static void ohci_free_iso_context('):s.index('static void ohci_free_iso_context(')+1200]
assert free.index('ohci_stop_iso(') < free.index('put_page(') < free.index('context_release(')
base = (root/'artifacts/ts1f-single-fill/ohci.c').read_text()
for name in ['ohci_start_iso', 'context_run']:
    def extract(text):
        at = re.search(r'\b'+name+r'\(', text).start()
        a = text.rfind('\nstatic ', 0, at)+1
        b = text.index('{', at); depth = 1; e = b+1
        while depth:
            depth += (text[e] == '{')-(text[e] == '}'); e += 1
        return text[a:e]
    assert extract(s) == extract(base), 'Receive START must remain identical'
prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uintptr_t dma_addr_t;
#define PAGE_SIZE 4096UL
#define CONTEXT_RUN 0x8000
#define CONTEXT_ACTIVE 0x400
#define CONTROL_SET(x) (x)
#define DMA_FROM_DEVICE 2
#define READ_ONCE(x) (assert(owned && mapped), (x))
struct page {u8 bytes[PAGE_SIZE];};
struct fw_ohci {struct {void *device;} card;};
struct iso_context {struct {struct fw_ohci *ohci; u32 regs;} context;
    struct page *rx_payload_page; dma_addr_t rx_payload_dma; bool rx_payload_pending;};
static u32 control; static bool owned, mapped;
static unsigned cpu_sync, device_sync, maps, reads, notices;
static struct page p;
static u32 reg_read(struct fw_ohci *o,u32 r) {(void)o;(void)r;return control;}
static void dma_sync_single_range_for_cpu(void *d,dma_addr_t a,size_t off,size_t n,int dir) {
    (void)d;assert(!owned&&!mapped&&a==0x200000&&off==0&&n==PAGE_SIZE&&dir==DMA_FROM_DEVICE);
    owned=true;++cpu_sync;
}
static void dma_rmb(void) {assert(owned&&!mapped);}
static void *kmap_local_page(struct page *page) {assert(owned&&!mapped&&page==&p);mapped=true;++maps;return p.bytes;}
static void kunmap_local(const void *ptr) {assert(owned&&mapped&&ptr==p.bytes);mapped=false;}
static void dma_sync_single_range_for_device(void *d,dma_addr_t a,size_t off,size_t n,int dir) {
    (void)d;assert(owned&&!mapped&&a==0x200000&&off==0&&n==PAGE_SIZE&&dir==DMA_FROM_DEVICE);
    owned=false;++device_sync;
}
/* Consume actual counts/prefix after ownership returned, not kernel printf syntax. */
static void notice_data(struct fw_ohci *o,const char *fmt,u32 regs,dma_addr_t *dma,
    unsigned long bytes,unsigned zeros,unsigned a5,unsigned other,int len,u8 *prefix) {
    (void)o;(void)fmt;assert(!owned&&!mapped&&regs==0x400&&*dma==0x200000);
    assert(bytes==PAGE_SIZE&&zeros==2&&a5==PAGE_SIZE-3&&other==1&&len==64);
    assert(prefix[0]==0&&prefix[1]==0&&prefix[2]==0x42&&prefix[63]==0xa5);++reads;++notices;
}
static void notice_skip(struct fw_ohci *o,const char *fmt,u32 regs,u32 ctrl,dma_addr_t *dma) {
    (void)o;(void)fmt;assert(!owned&&!mapped&&regs==0x400&&ctrl==control&&*dma==0x200000);++notices;
}
#define PICK(_1,_2,_3,_4,_5,_6,_7,_8,_9,_10,NAME,...) NAME
#define ohci_notice(...) PICK(__VA_ARGS__,notice_data,unused,unused,unused,unused,notice_skip)(__VA_ARGS__)
'''
tests = r'''
int main(void) {
    struct fw_ohci ohci={0};struct iso_context ctx={.context={&ohci,0x400},.rx_payload_dma=0x200000};
    memset(p.bytes,0xa5,sizeof p.bytes);p.bytes[0]=0;p.bytes[1]=0;p.bytes[2]=0x42;
    rx_payload_stopped(&ctx);assert(!cpu_sync&&!notices);
    ctx.rx_payload_page=&p;rx_payload_stopped(&ctx);assert(!cpu_sync&&!notices);
    ctx.rx_payload_pending=true;control=CONTEXT_RUN;rx_payload_stopped(&ctx);
    assert(ctx.rx_payload_pending&&!cpu_sync&&notices==1);
    control=CONTEXT_ACTIVE;rx_payload_stopped(&ctx);assert(ctx.rx_payload_pending&&!cpu_sync&&notices==2);
    control=0;rx_payload_stopped(&ctx);
    assert(!ctx.rx_payload_pending&&cpu_sync==1&&device_sync==1&&maps==1&&reads==1&&notices==3);
    rx_payload_stopped(&ctx);assert(cpu_sync==1&&device_sync==1&&reads==1);
    puts("PASS: actual STOP observer refuses RUN/ACTIVE, syncs full page before reads, returns ownership, copies correct prefix/counts, observes once; START unchanged");
}
'''
(out/'snapshot-host-test.c').write_text(prefix+function+tests)
cmd=['clang','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
     str(out/'snapshot-host-test.c'),'-o',str(out/'snapshot-host-test')]
r=subprocess.run(cmd,text=True,capture_output=True)
log=r.stdout+r.stderr
if not r.returncode:
    r=subprocess.run([str(out/'snapshot-host-test')],text=True,capture_output=True)
    log+=r.stdout+r.stderr
(out/'snapshot-host-test.log').write_text(log)
print(log)
if r.returncode:raise SystemExit(r.returncode)
manifest={'scope':'Default-off STOP-only synchronized first-page observer; mode/START/descriptor settings unchanged',
          'baseline_source_sha256':hashlib.sha256(base.encode()).hexdigest(),
          'files':{name:{'bytes':(out/name).stat().st_size,'sha256':hashlib.sha256((out/name).read_bytes()).hexdigest()}
                   for name in ['ohci.c','Makefile']},'host_observer_test_passed':True}
(out/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
