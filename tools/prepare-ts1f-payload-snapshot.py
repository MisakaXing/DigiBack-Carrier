#!/usr/bin/env python3
"""Add default-off STOP-only, DMA-synchronized first-page evidence to SCBF.

No receive mode/descriptor/status/IRQ/CSR sequencing changes. Uses an owned page
reference while its original DMA mapping is alive. Never scans arbitrary RAM.
"""
from pathlib import Path
import hashlib

ROOT=Path(__file__).resolve().parents[1]
BASE=ROOT/'artifacts/ts1f-single-fill/ohci.c'
assert hashlib.sha256(BASE.read_bytes()).hexdigest()=='b08cc0132fd442797bc04cb17450016417ae9d5e3d16ac6e97f6ddce0f6e9267'
s=BASE.read_text()
def change(old,new):
    global s
    assert s.count(old)==1,old[:100]
    s=s.replace(old,new)

change('#include <linux/init.h>','#include <linux/init.h>\n#include <linux/highmem.h>')
change('\tbool scbf_mode;\n};','''	bool scbf_mode;
	struct page *rx_payload_page;
	dma_addr_t rx_payload_dma;
	bool rx_payload_pending;
};''')
change('static bool param_scbf;', '''static bool param_rx_payload_snapshot;
module_param_named(rx_payload_snapshot, param_rx_payload_snapshot, bool, 0444);
MODULE_PARM_DESC(rx_payload_snapshot, "Default-off SCBF first-page snapshot only after inactive STOP and DMA synchronization");

static bool param_scbf;''')
helper=r'''
/* The matched core-cdev releases the context before buffer DMA unmap/free.
 * Queue holds an extra page reference; STOP runs before that mapping expires.
 * Inspect the whole first page only after RUN/ACTIVE clear and tasklet_kill,
 * including when no completed range was reported. Return ownership to device
 * for legal context reuse; copy the prefix before doing so. No camera access. */
static void rx_payload_stopped(struct iso_context *ctx)
{
	struct fw_ohci *ohci = ctx->context.ohci;
	struct page *page = ctx->rx_payload_page;
	u8 prefix[64];
	const u8 *p;
	unsigned int i, zeros = 0, a5 = 0;
	u32 control;

	if (!page || !ctx->rx_payload_pending)
		return;
	control = reg_read(ohci, CONTROL_SET(ctx->context.regs));
	if (control & (CONTEXT_RUN | CONTEXT_ACTIVE)) {
		ohci_notice(ohci, "RXDATA regs=%x skip_active=1 control=%08x dma=%pad\n",
			ctx->context.regs, control, &ctx->rx_payload_dma);
		return;
	}
	ctx->rx_payload_pending = false;
	dma_sync_single_range_for_cpu(ohci->card.device, ctx->rx_payload_dma,
				      0, PAGE_SIZE, DMA_FROM_DEVICE);
	dma_rmb();
	p = kmap_local_page(page);
	for (i = 0; i < PAGE_SIZE; ++i) {
		u8 value = READ_ONCE(p[i]);
		zeros += value == 0;
		a5 += value == 0xa5;
		if (i < sizeof(prefix))
			prefix[i] = value;
	}
	kunmap_local(p);
	dma_sync_single_range_for_device(ohci->card.device, ctx->rx_payload_dma,
					 0, PAGE_SIZE, DMA_FROM_DEVICE);
	ohci_notice(ohci, "RXDATA regs=%x skip_active=0 dma=%pad bytes=%lu zeros=%u a5=%u other=%u prefix=%*phN\n",
		ctx->context.regs, &ctx->rx_payload_dma, PAGE_SIZE,
		zeros, a5, (unsigned int)PAGE_SIZE - zeros - a5,
		(int)sizeof(prefix), prefix);
}

'''
change('static int ohci_stop_iso(struct fw_iso_context *base)',
       helper+'static int ohci_stop_iso(struct fw_iso_context *base)')
change('''	tasklet_kill(&ctx->context.tasklet);
	if (snapshot.pending)''','''	tasklet_kill(&ctx->context.tasklet);
	rx_payload_stopped(ctx);
	if (snapshot.pending)''')
change('''	ohci_stop_iso(base);
	context_release(&ctx->context);''','''	ohci_stop_iso(base);
	if (ctx->rx_payload_page) {
		put_page(ctx->rx_payload_page);
		ctx->rx_payload_page = NULL;
	}
	context_release(&ctx->context);''')
anchor='''	if (WARN_ON(offset & 3 || rest & 3 || page + z > buffer->page_count))
		return -EFAULT;

	for (i = 0; i < z; i++) {'''
change(anchor, '''	if (WARN_ON(offset & 3 || rest & 3 || page + z > buffer->page_count))
		return -EFAULT;

	if (param_rx_payload_snapshot && ctx->scbf_mode &&
	    !ctx->rx_payload_page && page == 0 && offset == 0 && rest > 0 &&
	    buffer->direction == DMA_FROM_DEVICE && buffer->page_count_mapped > 0) {
		ctx->rx_payload_page = buffer->pages[0];
		get_page(ctx->rx_payload_page);
		ctx->rx_payload_dma = page_private(buffer->pages[0]);
		ctx->rx_payload_pending = true;
	}
	for (i = 0; i < z; i++) {''')
OUT=ROOT/'artifacts/ts1f-payload-snapshot'
OUT.mkdir(parents=True,exist_ok=True)
(OUT/'ohci.c').write_text(s)
(OUT/'Makefile').write_text('obj-m += firewire-ohci.o\nfirewire-ohci-y := ohci.o\n')
print(hashlib.sha256(s.encode()).hexdigest(),OUT/'ohci.c')
print('Generated only. STOP-only diagnostic defaults off; no deployment or receive changes.')
