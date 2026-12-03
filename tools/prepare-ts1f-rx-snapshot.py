#!/usr/bin/env python3
"""Generate an isolated, default-off STOP-time OHCI RX diagnostic source."""
from pathlib import Path
import hashlib

root = Path(__file__).resolve().parents[1]
base = root / 'artifacts/ohci-ts1f-guid.c'
data = base.read_bytes()
assert hashlib.sha256(data).hexdigest() == '97aaaf3cbcf21f094328c4a2a9aad5f28408a91e186fb8f175f8659a6440ff32'
source = data.decode()

def change(old, new):
    global source
    assert source.count(old) == 1, old
    source = source.replace(old, new)

change('struct iso_context {', '''/* Diagnostic identity only: never retain a DMA descriptor pointer. */
struct rx_snapshot_record {
	u32 entry;
	u32 generation;
	bool pending;
	u8 baseline_count;
	struct descriptor baseline[2];
};

struct iso_context {''')
change('\tu8 tags;\n};', '''\tu8 tags;
	struct rx_snapshot_record rx_snapshot;
};''')
change('static bool param_remote_dma;', '''static bool param_rx_snapshot;
module_param_named(rx_snapshot, param_rx_snapshot, bool, 0444);
MODULE_PARM_DESC(rx_snapshot, "Default-off RX start/STOP descriptor diagnostic; no IRQ capture");

static bool param_remote_dma;''')
helpers = r'''
/* Caller holds ohci->lock. During STOP the original tasklet is already dead
 * and DMA must be inactive. An address outside live used memory is not read;
 * reuse at the same address must be assessed from baseline/current fields.
 * Copy at most two descriptors; Z remains separately visible in the entry. */
static unsigned int rx_snapshot_copy(struct iso_context *ctx, u32 entry,
				     struct descriptor snapshot[2])
{
	struct descriptor_buffer *b;
	dma_addr_t address = entry & ~0xfU;
	unsigned int count = min_t(unsigned int, entry & 0xf, 2);
	size_t offset, bytes = count * sizeof(*snapshot);
	unsigned int i;

	if (!count)
		return 0;
	list_for_each_entry(b, &ctx->context.buffer_list, list) {
		if (address < b->buffer_bus)
			continue;
		offset = address - b->buffer_bus;
		if (offset % sizeof(*snapshot) || b->used > b->buffer_size ||
		    offset >= b->used || bytes > b->used - offset)
			continue;
		dma_rmb();
		for (i = 0; i < count; ++i) {
			const struct descriptor *d = b->buffer + offset / sizeof(*d) + i;
			snapshot[i].req_count = READ_ONCE(d->req_count);
			snapshot[i].control = READ_ONCE(d->control);
			snapshot[i].data_address = READ_ONCE(d->data_address);
			snapshot[i].branch_address = READ_ONCE(d->branch_address);
			snapshot[i].res_count = READ_ONCE(d->res_count);
			snapshot[i].transfer_status = READ_ONCE(d->transfer_status);
		}
		return count;
	}
	return 0;
}

static void rx_snapshot_start(struct iso_context *ctx)
{
	unsigned long flags;

	if (!param_rx_snapshot || ctx->base.type != FW_ISO_CONTEXT_RECEIVE ||
	    ctx->context.running)
		return;
	spin_lock_irqsave(&ctx->context.ohci->lock, flags);
	ctx->rx_snapshot.entry = le32_to_cpu(ctx->context.last->branch_address);
	ctx->rx_snapshot.generation = ctx->context.ohci->generation;
	ctx->rx_snapshot.baseline_count = rx_snapshot_copy(ctx,
		ctx->rx_snapshot.entry, ctx->rx_snapshot.baseline);
	ctx->rx_snapshot.pending = true;
	spin_unlock_irqrestore(&ctx->context.ohci->lock, flags);
}

/* Called after the existing STOP and tasklet_kill, before context_release.
 * These observations cannot alone distinguish no transmission, a bad match,
 * a lost link packet, or a controller that did not execute the program. */
static void rx_snapshot_stopped(struct iso_context *ctx,
				const struct rx_snapshot_record *record, u32 before_control,
				u32 before_cmd, u32 before_match,
				u32 before_link, u32 before_node)
{
	struct fw_ohci *ohci = ctx->context.ohci;
	struct descriptor stopped[2];
	unsigned long flags;
	u32 after_control;
	unsigned int count = 0, i;

	after_control = reg_read(ohci, CONTROL_SET(ctx->context.regs));
	if (!(after_control & CONTEXT_ACTIVE)) {
		spin_lock_irqsave(&ohci->lock, flags);
		count = rx_snapshot_copy(ctx, record->entry, stopped);
		spin_unlock_irqrestore(&ohci->lock, flags);
	}
	ohci_notice(ohci, "RXSNAP regs=%x gen=%u entry=%08x z=%u truncated=%u pre=%08x cmd=%08x match=%08x link=%08x node=%08x post=%08x active_skip=%u baseline=%u stopped=%u\n",
		ctx->context.regs, record->generation,
		record->entry, record->entry & 0xf, (record->entry & 0xf) > 2,
		before_control, before_cmd, before_match, before_link, before_node,
		after_control, !!(after_control & CONTEXT_ACTIVE), record->baseline_count, count);
	for (i = 0; i < record->baseline_count + count; ++i) {
		bool baseline = i < record->baseline_count;
		unsigned int n = baseline ? i : i - record->baseline_count;
		const struct descriptor *d = baseline ? &record->baseline[n] : &stopped[n];
		ohci_notice(ohci, "RXSNAP %s[%u] ctrl=%04x req=%u res=%u status=%04x data=%08x branch=%08x\n",
			baseline ? "start" : "stop", n,
			le16_to_cpu(d->control), le16_to_cpu(d->req_count),
			le16_to_cpu(d->res_count), le16_to_cpu(d->transfer_status),
			le32_to_cpu(d->data_address), le32_to_cpu(d->branch_address));
	}
}

'''.replace('\\t', '\t')
change('static int ohci_start_iso(struct fw_iso_context *base,',
       helpers + 'static int ohci_start_iso(struct fw_iso_context *base,')
change('\t\tcontext_run(&ctx->context, control);',
       '\t\trx_snapshot_start(ctx);\n\t\tcontext_run(&ctx->context, control);')
old = '''	struct iso_context *ctx = container_of(base, struct iso_context, base);
	int index;

	switch (ctx->base.type) {'''
new = '''	struct iso_context *ctx = container_of(base, struct iso_context, base);
	struct rx_snapshot_record snapshot = {0};
	unsigned long flags;
	u32 before_control = 0, before_cmd = 0, before_match = 0;
	u32 before_link = 0, before_node = 0;
	int index;

	/* Claim once: free_iso calls STOP again after an explicit userspace STOP. */
	if (param_rx_snapshot && base->type == FW_ISO_CONTEXT_RECEIVE) {
		spin_lock_irqsave(&ohci->lock, flags);
		snapshot = ctx->rx_snapshot;
		ctx->rx_snapshot.pending = false;
		spin_unlock_irqrestore(&ohci->lock, flags);
	}
	if (snapshot.pending) {
		before_control = reg_read(ohci, CONTROL_SET(ctx->context.regs));
		before_cmd = reg_read(ohci, COMMAND_PTR(ctx->context.regs));
		before_match = reg_read(ohci, CONTEXT_MATCH(ctx->context.regs));
		before_link = reg_read(ohci, OHCI1394_LinkControlSet);
		before_node = reg_read(ohci, OHCI1394_NodeID);
	}

	switch (ctx->base.type) {'''
change(old, new)
change('\ttasklet_kill(&ctx->context.tasklet);\n\n\treturn 0;',
       '\ttasklet_kill(&ctx->context.tasklet);\n\tif (snapshot.pending)\n\t\trx_snapshot_stopped(ctx, &snapshot, before_control, before_cmd, before_match, before_link, before_node);\n\n\treturn 0;')
out = root / 'artifacts/ts1f-rx-snapshot'
out.mkdir(parents=True, exist_ok=True)
(out / 'ohci.c').write_text(source)
print(hashlib.sha256(source.encode()).hexdigest(), out / 'ohci.c')
print('Generated only. No module build, install, driver load, or reboot performed.')
