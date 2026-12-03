#!/usr/bin/env python3
"""Compile actual candidate START/channel functions against register mocks.

Not a full module build or DMA/IRQ validation. No target or devices accessed.
"""
from pathlib import Path
import subprocess
import json
import re

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'artifacts/ts1f-single-fill'
BUILD=OUT/'host-tests'
BUILD.mkdir(exist_ok=True)
s=(OUT/'ohci.c').read_text()

def function(name):
    pos=re.search(r'\b'+re.escape(name)+r'\(',s).start()
    start=s.rfind('\nstatic ',0,pos)+1
    body=s.index('{',pos)
    depth=1
    end=body+1
    while depth:
        depth+=(s[end]=='{')-(s[end]=='}')
        end+=1
    return s[start:end]+'\n'

prefix=r'''
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <errno.h>
typedef uint32_t u32;
typedef int32_t s32;
typedef uint64_t u64;
typedef uint8_t u8;
#define container_of(p,t,m) ((t*)((char*)(p)-offsetof(t,m)))
#define fw_ohci(c) ((struct fw_ohci*)(c))
#define le32_to_cpu(x) (x)
#define spin_lock_irqsave(lock,flags) do{(void)(lock);(flags)=0;}while(0)
#define spin_unlock_irqrestore(lock,flags) do{(void)(lock);(void)(flags);}while(0)
#define fallthrough __attribute__((fallthrough))
#define __ffs64(x) __builtin_ctzll(x)
#define IR_CONTEXT_BUFFER_FILL 0x80000000U
#define IR_CONTEXT_ISOCH_HEADER 0x40000000U
#define IR_CONTEXT_MULTI_CHANNEL_MODE 0x10000000U
#define IR_CONTEXT_CYCLE_MATCH_ENABLE 0x20000000U
#define IT_CONTEXT_CYCLE_MATCH_ENABLE 0x80000000U
#define CONTEXT_RUN 0x8000U
#define CONTEXT_ACTIVE 0x400U
#define FW_ISO_CONTEXT_TRANSMIT 0
#define FW_ISO_CONTEXT_RECEIVE 1
#define FW_ISO_CONTEXT_RECEIVE_MULTICHANNEL 2
#define CONTROL_SET(r) (r)
#define CONTROL_CLEAR(r) ((r)+4)
#define COMMAND_PTR(r) ((r)+12)
#define CONTEXT_MATCH(r) ((r)+16)
#define OHCI1394_IsoXmitIntEventClear 0xa4
#define OHCI1394_IsoXmitIntMaskSet 0xa8
#define OHCI1394_IsoRecvIntEventClear 0x94
#define OHCI1394_IsoRecvIntMaskSet 0x98
#define OHCI1394_IRMultiChanMaskHiClear 0x74
#define OHCI1394_IRMultiChanMaskLoClear 0x7c
#define OHCI1394_IRMultiChanMaskHiSet 0x70
#define OHCI1394_IRMultiChanMaskLoSet 0x78
struct descriptor {u32 branch_address;};
struct fw_ohci;
struct context {struct fw_ohci *ohci;u32 regs;bool running;struct descriptor *last;};
struct fw_iso_context {void *card;int type;int channel;};
struct iso_context {struct fw_iso_context base;struct context context;bool scbf_mode;u8 sync,tags;};
struct fw_ohci {struct iso_context *ir_context_list,*it_context_list;u64 ir_context_channels,mc_channels;int lock;u32 generation;};
static u32 regs[1024];
static unsigned channel_mask_writes,snapshots;
static void reg_write(struct fw_ohci *ohci,u32 addr,u32 value) {
    (void)ohci;assert(addr<sizeof regs);
    if (addr>=0x70&&addr<=0x7c) ++channel_mask_writes;
    if (addr==0x404) regs[0x400/4]&=~value;
    else if (addr==0x400) regs[addr/4]|=value;
    else regs[addr/4]=value;
}
static u32 reg_read(struct fw_ohci *ohci,u32 addr) {(void)ohci;return regs[addr/4];}
static void flush_writes(struct fw_ohci *ohci) {(void)ohci;}
static void rx_snapshot_start(struct iso_context *ctx) {(void)ctx;++snapshots;}
#define ohci_notice(ohci,...) do{(void)(ohci);printf(__VA_ARGS__);}while(0)
'''
body='\n'.join(function(n) for n in ['context_run','set_multichannel_mask','ohci_start_iso','ohci_set_iso_channels'])
tests=r'''
int main(void) {
    struct iso_context ctx[1]={0};struct descriptor last={.branch_address=0x1001};
    struct fw_ohci ohci={.ir_context_list=ctx,.it_context_list=ctx,.ir_context_channels=UINT64_MAX};
    ctx->base=(struct fw_iso_context){.card=&ohci,.type=FW_ISO_CONTEXT_RECEIVE_MULTICHANNEL,.channel=63};
    ctx->context=(struct context){.ohci=&ohci,.regs=0x400,.last=&last};ctx->scbf_mode=true;
    u64 channels=0;
    assert(ohci_set_iso_channels(&ctx->base,&channels)==-EINVAL);
    channels=3;assert(ohci_set_iso_channels(&ctx->base,&channels)==-EINVAL);
    ohci.ir_context_channels&=~(UINT64_C(1)<<19);
    channels=UINT64_C(1)<<19;
    assert(ohci_set_iso_channels(&ctx->base,&channels)==-EBUSY);
    channels=UINT64_C(1)<<5;
    assert(ohci_set_iso_channels(&ctx->base,&channels)==0);
    assert(ohci.mc_channels==(UINT64_C(1)<<5)&&!(ohci.ir_context_channels&(UINT64_C(1)<<5)));
    assert(channel_mask_writes==0);
    regs[0x400/4]=CONTEXT_ACTIVE;
    assert(ohci_start_iso(&ctx->base,-1,0,15)==-EBUSY);
    regs[0x400/4]=0;
    assert(ohci_start_iso(&ctx->base,-1,0,15)==0);
    assert(regs[0x400/4]==0x80008000U&&regs[0x410/4]==0xf0000005U);
    assert(regs[0x40c/4]==0x1001&&ctx->context.running&&snapshots==1);
    assert(ohci_start_iso(&ctx->base,-1,0,15)==-EBUSY);
    channels=UINT64_C(1)<<6;
    assert(ohci_set_iso_channels(&ctx->base,&channels)==-EBUSY&&ohci.mc_channels==(UINT64_C(1)<<5));
    ctx->context.running=false;reg_write(&ohci,0x404,CONTEXT_RUN);
    assert(ohci_set_iso_channels(&ctx->base,&channels)==0);
    assert((ohci.ir_context_channels&(UINT64_C(1)<<5))&&!(ohci.ir_context_channels&(UINT64_C(1)<<6)));
    assert(ohci_start_iso(&ctx->base,-1,0,15)==0&&regs[0x410/4]==0xf0000006U);
    ctx->context.running=false;reg_write(&ohci,0x404,CONTEXT_RUN);ohci.mc_channels=0;
    assert(ohci_start_iso(&ctx->base,-1,0,15)==-EINVAL);
    ctx->scbf_mode=false;ctx->base.type=FW_ISO_CONTEXT_RECEIVE;ctx->base.channel=3;
    assert(ohci_start_iso(&ctx->base,-1,0,15)==0&&regs[0x400/4]==0x40008000U&&regs[0x410/4]==0xf0000003U);
    ctx->context.running=false;ctx->base.type=FW_ISO_CONTEXT_RECEIVE_MULTICHANNEL;
    assert(ohci_start_iso(&ctx->base,-1,0,15)==0&&regs[0x400/4]==0xd0008000U);
    ctx->context.running=false;last.branch_address=0;
    assert(ohci_start_iso(&ctx->base,-1,0,15)==-ENODATA);
    puts("PASS: actual kernel START/channel functions select 80008000 and exact channel, reject invalid/busy masks, reserve channels, preserve PPB/MC, reject empty queue");
}
'''
p=BUILD/'kernel-functions.c';p.write_text(prefix+body+tests)
cmd=['clang','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(BUILD/'kernel-functions')]
r=subprocess.run(cmd,text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
log='$ '+' '.join(cmd)+'\n'+r.stdout
if not r.returncode:
    r=subprocess.run([str(BUILD/'kernel-functions')],text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    log+=r.stdout
(OUT/'kernel-function-tests.log').write_text(log)
print(r.stdout.strip())
if r.returncode:raise SystemExit(r.returncode)
(OUT/'kernel-function-verification.json').write_text(json.dumps({'passed':True,
    'scope':'Extracted actual functions with host register mocks; not a full kernel module build or physical execution',
    'functions':['context_run','set_multichannel_mask','ohci_start_iso','ohci_set_iso_channels']},indent=2)+'\n')
