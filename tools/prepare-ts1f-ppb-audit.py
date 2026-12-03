#!/usr/bin/env python3
"""Generate default-off PPB descriptor statistics and STOP-only six-page audit."""
from pathlib import Path
import hashlib
import json

root = Path(__file__).resolve().parents[1]
base = root / 'artifacts/ohci-ts1f-guid.c'
assert hashlib.sha256(base.read_bytes()).hexdigest() == '97aaaf3cbcf21f094328c4a2a9aad5f28408a91e186fb8f175f8659a6440ff32'
s = base.read_text()
def change(old, new):
    global s
    assert s.count(old) == 1, old[:100]
    s = s.replace(old, new)

change('#include <linux/init.h>', '#include <linux/init.h>\n#include <linux/highmem.h>')
change('struct iso_context {', '''struct ppb_audit_page {
	struct page *page;
	dma_addr_t dma;
	u32 slot;
};
struct iso_context {''')
change('\tu8 tags;\n};', '''	u8 tags;
	struct ppb_audit_page audit_pages[6];
	u32 audit_packets, audit_status[32], audit_residual;
	bool audit_reported;
};''')
change('static int param_quirks;', '''static bool param_ppb_audit;
module_param_named(ppb_audit, param_ppb_audit, bool, 0444);
MODULE_PARM_DESC(ppb_audit, "Default-off PPB status histogram and inactive STOP synchronized six-page audit");

static int param_quirks;''')
change('''	while (!(d->control & cpu_to_le16(DESCRIPTOR_BRANCH_ALWAYS))) {
		d++;''', '''	if (param_ppb_audit) {
		ctx->audit_packets++;
		for (pd = d; pd <= last; pd++) {
			u16 status = le16_to_cpu(READ_ONCE(pd->transfer_status));
			ctx->audit_status[status & 31]++;
			ctx->audit_residual += le16_to_cpu(READ_ONCE(pd->res_count)) != 0;
		}
	}
	while (!(d->control & cpu_to_le16(DESCRIPTOR_BRANCH_ALWAYS))) {
		d++;''')
helper = r'''
/* No payload reads in IRQ/tasklet. Buffer remains DMA-mapped until cdev frees
 * the context; held page references are released before that unmap/free. */
static void ppb_audit_stopped(struct iso_context *ctx)
{
	struct fw_ohci *ohci = ctx->context.ohci;
	u32 control;
	unsigned int i, j;
	if (!param_ppb_audit || ctx->base.type != FW_ISO_CONTEXT_RECEIVE ||
	    ctx->audit_reported)
		return;
	control = reg_read(ohci, CONTROL_SET(ctx->context.regs));
	if (control & (CONTEXT_RUN | CONTEXT_ACTIVE)) {
		ohci_notice(ohci, "PPBAUDIT skip_active=1 control=%08x\n", control);
		return;
	}
	ctx->audit_reported = true;
	ohci_notice(ohci, "PPBAUDIT packets=%u residual_descriptors=%u control=%08x\n",
		ctx->audit_packets, ctx->audit_residual, control);
	for (i = 0; i < 32; i++)
		if (ctx->audit_status[i])
			ohci_notice(ohci, "PPBSTATUS event=%02x descriptors=%u\n",
				i, ctx->audit_status[i]);
	for (i = 0; i < ARRAY_SIZE(ctx->audit_pages); i++) {
		struct ppb_audit_page *a = &ctx->audit_pages[i];
		const u8 *p;
		u8 prefix[64];
		u32 hash = 2166136261U, zeros = 0, a5 = 0;
		if (!a->page)
			continue;
		dma_sync_single_range_for_cpu(ohci->card.device, a->dma,
			0, PAGE_SIZE, DMA_FROM_DEVICE);
		dma_rmb();
		p = kmap_local_page(a->page);
		for (j = 0; j < PAGE_SIZE; j++) {
			u8 v = READ_ONCE(p[j]);
			hash = (hash ^ v) * 16777619U;
			zeros += v == 0;
			a5 += v == 0xa5;
			if (j < sizeof(prefix))
				prefix[j] = v;
		}
		kunmap_local(p);
		dma_sync_single_range_for_device(ohci->card.device, a->dma,
			0, PAGE_SIZE, DMA_FROM_DEVICE);
		ohci_notice(ohci, "PPBPAGE slot=%u dma=%pad bytes=%lu zeros=%u a5=%u fnv=%08x prefix=%*phN\n",
			a->slot, &a->dma, PAGE_SIZE, zeros, a5, hash,
			(int)sizeof(prefix), prefix);
	}
}

'''
change('static int ohci_stop_iso(struct fw_iso_context *base)', helper + 'static int ohci_stop_iso(struct fw_iso_context *base)')
change('''	tasklet_kill(&ctx->context.tasklet);

	return 0;
}

static void ohci_free_iso_context''', '''	tasklet_kill(&ctx->context.tasklet);
	ppb_audit_stopped(ctx);

	return 0;
}

static void ohci_free_iso_context''')
change('''	ohci_stop_iso(base);
	context_release(&ctx->context);''', '''	ohci_stop_iso(base);
	for (index = 0; index < ARRAY_SIZE(ctx->audit_pages); index++) {
		if (ctx->audit_pages[index].page) {
			put_page(ctx->audit_pages[index].page);
			ctx->audit_pages[index].page = NULL;
		}
	}
	context_release(&ctx->context);''')
change('''	payload_per_buffer = packet->payload_length / packet_count;

	for (i = 0; i < packet_count; i++) {''', '''	payload_per_buffer = packet->payload_length / packet_count;

	if (param_ppb_audit && PAGE_SIZE == 4096 && packet_count == 1 &&
	    payload_per_buffer == PAGE_SIZE && offset == 0 &&
	    buffer->direction == DMA_FROM_DEVICE && page < buffer->page_count_mapped) {
		static const u32 slots[6] = {0, 1, 127, 4095, 8191, 11088};
		for (i = 0; i < ARRAY_SIZE(slots); i++) {
			struct ppb_audit_page *a = &ctx->audit_pages[i];
			if (page == slots[i] && !a->page) {
				a->page = buffer->pages[page];
				get_page(a->page);
				a->dma = page_private(a->page);
				a->slot = page;
			}
		}
	}
	for (i = 0; i < packet_count; i++) {''')
out = root / 'artifacts/ts1f-ppb-audit'
out.mkdir(exist_ok=True)
(out / 'ohci.c').write_text(s)
(out / 'Makefile').write_text('obj-m += firewire-ohci.o\nfirewire-ohci-y := ohci.o\n')
manifest = {'base_sha256': hashlib.sha256(base.read_bytes()).hexdigest(), 'files': {n: {'sha256': hashlib.sha256((out / n).read_bytes()).hexdigest()} for n in ['ohci.c', 'Makefile']}}
(out / 'manifest.json').write_text(json.dumps(manifest, indent=2))
print(json.dumps(manifest))
