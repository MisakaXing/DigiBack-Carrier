#!/usr/bin/env python3
"""Run the real generated STOP helper with DMA ownership and bounds mocks."""
from pathlib import Path
import hashlib
import json
import re
import subprocess

root = Path(__file__).resolve().parents[1]
out = root / 'artifacts/ts1f-ppb-audit'
s = (out/'ohci.c').read_text()
base = (root/'artifacts/ohci-ts1f-guid.c').read_text()

def function(text, name):
    m = re.search(r'^static [^;\n]*\b'+name+r'\([^;]*?\)\n\{', text, re.M)
    assert m, name
    pos = text.index('{', m.start()); depth = 1; end = pos+1
    while depth:
        depth += (text[end]=='{')-(text[end]=='}'); end += 1
    return text[m.start():end]

helper = function(s, 'ppb_audit_stopped')
stop = function(s, 'ohci_stop_iso')
assert stop.index('context_stop(') < stop.index('tasklet_kill(') < stop.index('ppb_audit_stopped(')
free = function(s, 'ohci_free_iso_context')
assert free.index('ohci_stop_iso(') < free.index('put_page(') < free.index('context_release(')
for name in ['ohci_start_iso', 'context_run', 'context_stop']:
    assert function(s,name)==function(base,name), name+' changed'
handler = function(s, 'handle_ir_packet_per_buffer')
assert handler.index('if (param_ppb_audit)') > handler.index('if (pd > last)')
assert 'READ_ONCE(pd->transfer_status)' in handler
queue = function(s, 'queue_iso_packet_per_buffer')
assert 'PAGE_SIZE == 4096 && packet_count == 1' in queue
assert 'payload_per_buffer == PAGE_SIZE && offset == 0' in queue
assert 'page < buffer->page_count_mapped' in queue
assert queue.index('get_page(a->page)') < queue.index('for (i = 0; i < packet_count; i++)')
allocation = function(s, 'ohci_allocate_iso_context')
assert 'memset(ctx, 0, sizeof(*ctx))' in allocation

# The matched core destroys the context (STOP + page ref release) before DMA
# buffer unmap. Holding a page ref alone would not establish that guarantee.
cdev = (root/'evidence/scbf-preparation-20261115/matched-core-inputs/core-cdev.c').read_text()
release = cdev[cdev.index('static int fw_device_op_release('):]
assert release.index('fw_iso_context_destroy(') < release.index('fw_iso_buffer_destroy(')

patterns = [bytes([0])*4096, bytes([0xa5])*4096, bytes(range(256))*16,
            b'\x40\0\0\x80'+bytes(4092), bytes([0xff])*4096,
            bytes((i*37+11)%256 for i in range(4096))]
hashes=[]
for b in patterns:
    h=2166136261
    for v in b: h=((h^v)*16777619)&0xffffffff
    hashes.append(h)

prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uintptr_t dma_addr_t;
#define PAGE_SIZE 4096UL
#define CONTEXT_RUN 0x8000
#define CONTEXT_ACTIVE 0x400
#define CONTROL_SET(x) (x)
#define DMA_FROM_DEVICE 2
#define FW_ISO_CONTEXT_RECEIVE 1
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
struct page {u8 bytes[PAGE_SIZE];};
struct fw_ohci {struct {void *device;} card;};
struct ppb_audit_page {struct page *page;dma_addr_t dma;u32 slot;};
struct iso_context {struct {struct fw_ohci *ohci;u32 regs;} context;struct {int type;} base;
 struct ppb_audit_page audit_pages[6];u32 audit_packets,audit_status[32],audit_residual;bool audit_reported;};
static struct page pages[6];
static bool param_ppb_audit, owned[6], mapped[6];
static int current=-1; static u32 control;
static unsigned syncs, returns, maps, unmaps, reads, skips, summaries, statuses;
static unsigned seen_mask;
static u32 expected_hash[6] = {HASHES};
static unsigned page_index(dma_addr_t a) {assert(a>=0x200000&&a<0x206000&&!(a&4095));return (a-0x200000)/4096;}
static u8 checked_read(const u8 *p) {
 assert(current>=0&&owned[current]&&mapped[current]);
 assert(p>=pages[current].bytes&&p<pages[current].bytes+PAGE_SIZE);return *p;
}
#define READ_ONCE(x) checked_read(&(x))
static u32 reg_read(struct fw_ohci *o,u32 r) {(void)o;assert(r==0x400);return control;}
static void dma_sync_single_range_for_cpu(void *d,dma_addr_t a,size_t off,size_t n,int dir) {
 (void)d;unsigned i=page_index(a);assert(current==-1&&!owned[i]&&!mapped[i]);
 assert(off==0&&n==PAGE_SIZE&&dir==DMA_FROM_DEVICE);owned[i]=true;current=i;++syncs;
}
static void dma_rmb(void) {assert(current>=0&&owned[current]&&!mapped[current]);}
static void *kmap_local_page(struct page *p) {assert(current>=0&&p==&pages[current]&&owned[current]&&!mapped[current]);mapped[current]=true;++maps;return p->bytes;}
static void kunmap_local(const void *p) {assert(current>=0&&p==pages[current].bytes&&mapped[current]);mapped[current]=false;++unmaps;}
static void dma_sync_single_range_for_device(void *d,dma_addr_t a,size_t off,size_t n,int dir) {
 (void)d;unsigned i=page_index(a);assert(current==(int)i&&owned[i]&&!mapped[i]);
 assert(off==0&&n==PAGE_SIZE&&dir==DMA_FROM_DEVICE);owned[i]=false;current=-1;++returns;
}
static void notice(struct fw_ohci *o,const char *fmt,...) {
 (void)o;assert(current==-1);va_list ap;va_start(ap,fmt);
 if(strstr(fmt,"skip_active")){assert(va_arg(ap,u32)==control);++skips;}
 else if(strstr(fmt,"PPBAUDIT packets")) {
  assert(va_arg(ap,u32)==42&&va_arg(ap,u32)==7&&va_arg(ap,u32)==control);++summaries;
 } else if(strstr(fmt,"PPBSTATUS")) {
  unsigned event=va_arg(ap,unsigned),n=va_arg(ap,u32);assert(event==17&&n==84);++statuses;
 } else {
  assert(strstr(fmt,"PPBPAGE"));unsigned slot=va_arg(ap,u32);dma_addr_t *a=va_arg(ap,dma_addr_t*);
  unsigned i=page_index(*a);assert(slot==100+i&&!(seen_mask&(1U<<i)));seen_mask|=1U<<i;
  assert(va_arg(ap,unsigned long)==PAGE_SIZE);unsigned zeros=va_arg(ap,u32),a5=va_arg(ap,u32),hash=va_arg(ap,u32);
  assert(hash==expected_hash[i]);unsigned z=0,f=0;for(unsigned j=0;j<PAGE_SIZE;j++){z+=pages[i].bytes[j]==0;f+=pages[i].bytes[j]==0xa5;}
  assert(zeros==z&&a5==f);assert(va_arg(ap,int)==64);u8 *p=va_arg(ap,u8*);assert(!memcmp(p,pages[i].bytes,64));++reads;
 }
 va_end(ap);
}
#define ohci_notice notice
'''.replace('HASHES',','.join(str(h)+'U' for h in hashes))
tests = r'''
int main(void) {
 struct fw_ohci ohci={0};struct iso_context ctx={.context={&ohci,0x400},.base={FW_ISO_CONTEXT_RECEIVE},.audit_packets=42,.audit_residual=7};ctx.audit_status[17]=84;
 for(unsigned i=0;i<6;i++){ctx.audit_pages[i].page=&pages[i];ctx.audit_pages[i].dma=0x200000+i*4096;ctx.audit_pages[i].slot=100+i;}
 memset(pages[0].bytes,0,4096);memset(pages[1].bytes,0xa5,4096);
 for(unsigned j=0;j<4096;j++){pages[2].bytes[j]=j;pages[5].bytes[j]=j*37+11;}
 memset(pages[3].bytes,0,4096);pages[3].bytes[0]=0x40;pages[3].bytes[3]=0x80;memset(pages[4].bytes,0xff,4096);
 ppb_audit_stopped(&ctx);assert(!syncs&&!summaries&&!ctx.audit_reported);
 param_ppb_audit=true;ctx.base.type=2;ppb_audit_stopped(&ctx);assert(!syncs&&!summaries&&!ctx.audit_reported);ctx.base.type=1;
 control=CONTEXT_RUN;ppb_audit_stopped(&ctx);control=CONTEXT_ACTIVE;ppb_audit_stopped(&ctx);
 control=0xffffffff;ppb_audit_stopped(&ctx);assert(skips==3&&!ctx.audit_reported&&!syncs);
 control=0;ppb_audit_stopped(&ctx);assert(ctx.audit_reported&&syncs==6&&returns==6&&maps==6&&unmaps==6&&reads==6&&seen_mask==63&&summaries==1&&statuses==1);
 ppb_audit_stopped(&ctx);assert(syncs==6&&summaries==1);
 ctx.audit_reported=false;for(unsigned i=0;i<6;i++)ctx.audit_pages[i].page=NULL;
 ppb_audit_stopped(&ctx);assert(ctx.audit_reported&&syncs==6&&summaries==2);
 puts("PASS: real STOP helper rejects disabled/TX/RUN/ACTIVE/ejected; synchronizes exactly six mapped pages before bounded reads; checks FNV/counts/prefix; returns DMA ownership; observes once; empty pages safe. START/context controls identical; matched cdev destroys context before unmap.");
}
'''
(out/'ppb-host-test.c').write_text(prefix+helper+tests)
cmd=['clang','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(out/'ppb-host-test.c'),'-o',str(out/'ppb-host-test')]
r=subprocess.run(cmd,capture_output=True,text=True);log=r.stdout+r.stderr
if not r.returncode:
    r=subprocess.run([str(out/'ppb-host-test')],capture_output=True,text=True);log+=r.stdout+r.stderr
(out/'ppb-host-test.log').write_text(log);print(log)
if r.returncode:raise SystemExit(r.returncode)
result={'scope':'actual generated STOP helper with page/ownership mocks and source-bound lifecycle/START checks; no hardware validation', 'source_sha256':hashlib.sha256(s.encode()).hexdigest(),'passed':True}
(out/'ppb-host-verification.json').write_text(json.dumps(result,indent=2)+'\n')
