#!/usr/bin/env python3
"""Generate an isolated, default-off, observational PPB role-audit candidate.

No build/install/board operation. Exact base SHA and source invariants are checked.
Host tests live beside the generated source, run separately with test-host.py.
"""
from pathlib import Path
import hashlib
import json
import re

ROOT = Path(__file__).resolve().parents[1]
BASE = ROOT / 'artifacts/ohci-ts1f-guid.c'
BASE_SHA = '97aaaf3cbcf21f094328c4a2a9aad5f28408a91e186fb8f175f8659a6440ff32'
assert hashlib.sha256(BASE.read_bytes()).hexdigest() == BASE_SHA
original = BASE.read_text()
source = original


def change(old, new):
    global source
    assert source.count(old) == 1, old[:100]
    source = source.replace(old, new)


structures = r'''
/* PPB_ROLE_STRUCTS_BEGIN: bounded coherent-descriptor observations only. */
#define PPB_ROLE_SAMPLES 6
#define PPB_ROLE_DESC_MAX 18
struct ppb_role_stats {
	u64 descriptors, status_zero, residual_nonzero, residual_gt_request;
	u64 request_mismatch, request_bytes, residual_bytes;
	u64 event[32], high_bit[11];
	u16 status_high_or;
};
struct ppb_role_descriptor {
	u16 control, request, residual, status;
	u32 data, branch;
	dma_addr_t coherent_dma;
	bool coherent_dma_known;
};
struct ppb_role_sample {
	u64 slot;
	u32 wire_length, descriptor_count, captured_descriptors;
	u8 bus_header[8];
	bool seen;
	struct ppb_role_descriptor descriptor[PPB_ROLE_DESC_MAX];
};
struct ppb_role_audit {
	u64 packets, capacity_ne_wire, completed_lt_wire;
	struct ppb_role_stats role[2]; /* 0=header, 1=payload; zero is not error */
	struct ppb_role_sample sample[PPB_ROLE_SAMPLES];
};
/* PPB_ROLE_STRUCTS_END */
'''
change('struct iso_context {', structures + '\nstruct iso_context {')
change('\tu8 tags;\n};', '''\tu8 tags;
\tstruct ppb_role_audit *ppb_role;
\tbool ppb_role_reported;
};''')
change('static int param_quirks;', '''static bool param_ppb_role_audit;
module_param_named(ppb_role_audit, param_ppb_role_audit, bool, 0444);
MODULE_PARM_DESC(ppb_role_audit, "Default-off PPB role statistics; bounded coherent descriptor records; inactive STOP output only");

static int param_quirks;''')

helpers = r'''
/* No payload reads, DMA syncs, logging or mutation of descriptor programs here.
 * Called only after the unchanged PPB completion/sync/header-copy path.
 * A sample is a field-by-field observation, not an atomic hardware snapshot. */
static int ppb_role_sample_index(u64 slot)
{
	static const u32 slots[PPB_ROLE_SAMPLES] = {0, 1, 127, 4095, 8191, 11088};
	unsigned int i;
	for (i = 0; i < ARRAY_SIZE(slots); i++)
		if (slot == slots[i])
			return i;
	return -1;
}

static bool ppb_role_descriptor_bus(struct context *context,
				  struct descriptor *d, dma_addr_t *bus)
{
	struct descriptor_buffer *buffer;
	unsigned long address = (unsigned long)d;
	unsigned long flags;
	bool found = false;
	/* PPB tasklet and cdev flush invoke the callback without ohci->lock.
	 * Queue-side allocation/list movement can run concurrently with callbacks. */
	spin_lock_irqsave(&context->ohci->lock, flags);
	list_for_each_entry(buffer, &context->buffer_list, list) {
		unsigned long begin = (unsigned long)buffer->buffer;
		if (address >= begin && address - begin < buffer->used) {
			*bus = buffer->buffer_bus + (address - begin);
			found = true;
			break;
		}
	}
	spin_unlock_irqrestore(&context->ohci->lock, flags);
	return found;
}

static void ppb_role_observe(struct iso_context *ctx, struct descriptor *d,
			     struct descriptor *last)
{
	struct ppb_role_audit *audit = ctx->ppb_role;
	struct ppb_role_sample *sample = NULL;
	struct descriptor *pd;
	__le32 bus_header[2];
	u32 wire_length, capacity = 0, completed = 0;
	unsigned int n = 0, bit, role;
	int index;
	if (!audit)
		return;
	bus_header[0] = READ_ONCE(((__le32 *)(last + 1))[0]);
	bus_header[1] = READ_ONCE(((__le32 *)(last + 1))[1]);
	wire_length = le32_to_cpu(bus_header[1]) >> 16;
	index = ppb_role_sample_index(audit->packets);
	if (index >= 0) {
		sample = &audit->sample[index];
		sample->seen = true;
		sample->slot = audit->packets;
		sample->wire_length = wire_length;
		memcpy(sample->bus_header, bus_header, sizeof(bus_header));
	}
	for (pd = d; pd <= last; pd++, n++) {
		struct ppb_role_stats *stats;
		u16 control = le16_to_cpu(READ_ONCE(pd->control));
		u16 req = le16_to_cpu(READ_ONCE(pd->req_count));
		u16 res = le16_to_cpu(READ_ONCE(pd->res_count));
		u16 status = le16_to_cpu(READ_ONCE(pd->transfer_status));
		u32 data = le32_to_cpu(READ_ONCE(pd->data_address));
		u32 branch = le32_to_cpu(READ_ONCE(pd->branch_address));
		role = pd == d ? 0 : 1;
		stats = &audit->role[role];
		stats->descriptors++;
		stats->status_zero += status == 0;
		stats->event[status & 31]++;
		stats->status_high_or |= status & 0xffe0;
		for (bit = 5; bit < 16; bit++)
			stats->high_bit[bit - 5] += !!(status & (1U << bit));
		stats->residual_nonzero += res != 0;
		stats->residual_gt_request += res > req;
		stats->request_bytes += req;
		stats->residual_bytes += res;
		/* Structural request checks, not a claim that short ISO packets fail.
		 * Payload descriptors must fit their single mapped page segment. */
		stats->request_mismatch += role == 0 ?
			req != max(ctx->base.header_size, (size_t)8) :
			(req == 0 || req > PAGE_SIZE - (data & ~PAGE_MASK));
		if (role == 1) {
			capacity += req;
			if (res <= req)
				completed += req - res;
		}
		if (sample && n < ARRAY_SIZE(sample->descriptor)) {
			struct ppb_role_descriptor *record = &sample->descriptor[n];
			record->control = control;
			record->request = req;
			record->residual = res;
			record->status = status;
			record->data = data;
			record->branch = branch;
			record->coherent_dma_known = ppb_role_descriptor_bus(
				&ctx->context, pd, &record->coherent_dma);
			sample->captured_descriptors++;
		}
	}
	if (sample)
		sample->descriptor_count = n;
	audit->capacity_ne_wire += capacity != wire_length;
	audit->completed_lt_wire += completed < wire_length;
	audit->packets++;
}

/* Read-only device configuration, never DMA setup. Presence is not ops identity,
 * nor proof of direct/bounce/IOMMU mapping; do not include dma-map-ops.h here. */
static void ppb_role_dma_info(struct fw_ohci *ohci, const char *stage)
{
	struct device *dev = ohci->card.device;
	int coherent = 1, ops_present = -1, ops_bypass = -1;
	if (!param_ppb_role_audit)
		return;
#if defined(CONFIG_ARCH_HAS_SYNC_DMA_FOR_DEVICE) || \
    defined(CONFIG_ARCH_HAS_SYNC_DMA_FOR_CPU) || \
    defined(CONFIG_ARCH_HAS_SYNC_DMA_FOR_CPU_ALL)
	coherent = dev->dma_coherent;
#endif
#ifdef CONFIG_DMA_OPS
	ops_present = dev->dma_ops != NULL;
#endif
#ifdef CONFIG_DMA_OPS_BYPASS
	ops_bypass = dev->dma_ops_bypass;
#endif
	ohci_notice(ohci, "PPBROLEDMA stage=%s mask_present=%u mask=%016llx coherent_mask=%016llx bus_limit=%016llx coherent=%d ops_present=%d ops_bypass=%d\n",
		stage, dev->dma_mask != NULL,
		(unsigned long long)(dev->dma_mask ? READ_ONCE(*dev->dma_mask) : 0),
		(unsigned long long)READ_ONCE(dev->coherent_dma_mask),
		(unsigned long long)READ_ONCE(dev->bus_dma_limit),
		coherent, ops_present, ops_bypass);
}

/* Values already read by original probe, before any GUID fallback writes. */
static void ppb_role_probe_info(struct fw_ohci *ohci, u32 bus_options,
				u32 max_receive, u32 link_speed, u64 hardware_guid)
{
	if (param_ppb_role_audit)
		ohci_notice(ohci, "PPBROLEINIT bus_options=%08x max_receive=%u link_speed=%u hardware_guid=%016llx\n",
			bus_options, max_receive, link_speed,
			(unsigned long long)hardware_guid);
}

'''
change('static int handle_ir_packet_per_buffer(', helpers + 'static int handle_ir_packet_per_buffer(')
change('''	copy_iso_headers(ctx, (u32 *) (last + 1));

	if (last->control''', '''	copy_iso_headers(ctx, (u32 *) (last + 1));
	ppb_role_observe(ctx, d - (last - d), last);

	if (last->control''')
# The original handler advances d during payload synchronization. Retain its
# unmodified incoming pointer for observation, without changing the traversal.
change('''	struct descriptor *pd;
	u32 buffer_dma;

	for (pd = d; pd <= last; pd++)''', '''	struct descriptor *pd, *role_first = d;
	u32 buffer_dma;

	for (pd = d; pd <= last; pd++)''')
change('ppb_role_observe(ctx, d - (last - d), last);', 'ppb_role_observe(ctx, role_first, last);')

stopped = r'''
/* Called only after original context_stop + tasklet_kill. No descriptor or
 * payload memory is dereferenced here: records were bounded copies. */
static void ppb_role_stopped(struct iso_context *ctx)
{
	struct fw_ohci *ohci = ctx->context.ohci;
	struct ppb_role_audit *audit = ctx->ppb_role;
	u32 control;
	unsigned int role, i, j;
	if (!param_ppb_role_audit || ctx->base.type != FW_ISO_CONTEXT_RECEIVE ||
	    ctx->ppb_role_reported)
		return;
	control = reg_read(ohci, CONTROL_SET(ctx->context.regs));
	if (control & (CONTEXT_RUN | CONTEXT_ACTIVE))
		return; /* also rejects an ejected-controller all-ones read */
	ctx->ppb_role_reported = true;
	ppb_role_dma_info(ohci, "inactive-stop");
	if (!audit) {
		ohci_notice(ohci, "PPBROLE unavailable=allocation control=%08x\n", control);
		return;
	}
	ohci_notice(ohci, "PPBROLE packets=%llu capacity_ne_wire=%llu completed_lt_wire=%llu control=%08x sample_limit=%u descriptor_limit=%u\n",
		(unsigned long long)audit->packets,
		(unsigned long long)audit->capacity_ne_wire,
		(unsigned long long)audit->completed_lt_wire, control,
		PPB_ROLE_SAMPLES, PPB_ROLE_DESC_MAX);
	for (role = 0; role < ARRAY_SIZE(audit->role); role++) {
		struct ppb_role_stats *stats = &audit->role[role];
		ohci_notice(ohci, "PPBROLESTAT role=%s descriptors=%llu status_zero=%llu residual_nonzero=%llu residual_gt_request=%llu structural_req_mismatch=%llu req_bytes=%llu res_bytes=%llu status_high_or=%04x\n",
			role ? "payload" : "header",
			(unsigned long long)stats->descriptors,
			(unsigned long long)stats->status_zero,
			(unsigned long long)stats->residual_nonzero,
			(unsigned long long)stats->residual_gt_request,
			(unsigned long long)stats->request_mismatch,
			(unsigned long long)stats->request_bytes,
			(unsigned long long)stats->residual_bytes,
			stats->status_high_or);
		for (i = 0; i < ARRAY_SIZE(stats->event); i++)
			if (stats->event[i])
				ohci_notice(ohci, "PPBROLEEVENT role=%s event=%02x descriptors=%llu\n",
					role ? "payload" : "header", i,
					(unsigned long long)stats->event[i]);
		for (i = 0; i < ARRAY_SIZE(stats->high_bit); i++)
			if (stats->high_bit[i])
				ohci_notice(ohci, "PPBROLEHIGH role=%s bit=%u descriptors=%llu\n",
					role ? "payload" : "header", i + 5,
					(unsigned long long)stats->high_bit[i]);
	}
	for (i = 0; i < ARRAY_SIZE(audit->sample); i++) {
		struct ppb_role_sample *sample = &audit->sample[i];
		if (!sample->seen)
			continue;
		ohci_notice(ohci, "PPBROLESAMPLE slot=%llu wire_length=%u descriptors=%u captured=%u bus_header_memory=%*phN\n",
			(unsigned long long)sample->slot, sample->wire_length,
			sample->descriptor_count, sample->captured_descriptors,
			(int)sizeof(sample->bus_header), sample->bus_header);
		for (j = 0; j < sample->captured_descriptors; j++) {
			struct ppb_role_descriptor *record = &sample->descriptor[j];
			ohci_notice(ohci, "PPBROLEDESC slot=%llu index=%u role=%s control=%04x req=%u res=%u status=%04x event=%02x high=%04x data=%08x branch=%08x coherent_known=%u coherent_dma=%pad\n",
				(unsigned long long)sample->slot, j,
				j ? "payload" : "header", record->control,
				record->request, record->residual, record->status,
				record->status & 31, record->status & 0xffe0,
				record->data, record->branch,
				record->coherent_dma_known, &record->coherent_dma);
		}
	}
}

'''
change('static int ohci_stop_iso(struct fw_iso_context *base)', stopped + 'static int ohci_stop_iso(struct fw_iso_context *base)')
change('''	tasklet_kill(&ctx->context.tasklet);

	return 0;
}

static void ohci_free_iso_context''', '''	tasklet_kill(&ctx->context.tasklet);
	ppb_role_stopped(ctx);

	return 0;
}

static void ohci_free_iso_context''')
change('''	ohci_stop_iso(base);
	context_release(&ctx->context);''', '''	ohci_stop_iso(base);
	kfree(ctx->ppb_role);
	ctx->ppb_role = NULL;
	context_release(&ctx->context);''')
change('''		ctx->mc_completed = 0;
	}

	return &ctx->base;''', '''		ctx->mc_completed = 0;
	}
	/* Audit allocation is optional: its failure must not fail/change RX. */
	if (param_ppb_role_audit && type == FW_ISO_CONTEXT_RECEIVE)
		ctx->ppb_role = kzalloc(sizeof(*ctx->ppb_role), GFP_KERNEL);

	return &ctx->base;''')
change('''	pci_set_drvdata(dev, ohci);

	spin_lock_init''', '''	pci_set_drvdata(dev, ohci);
	ppb_role_dma_info(ohci, "probe");

	spin_lock_init''')


change('''	guid = ((u64) reg_read(ohci, OHCI1394_GUIDHi) << 32) |
		reg_read(ohci, OHCI1394_GUIDLo);
	if (!guid''', '''	guid = ((u64) reg_read(ohci, OHCI1394_GUIDHi) << 32) |
		reg_read(ohci, OHCI1394_GUIDLo);
	ppb_role_probe_info(ohci, bus_options, max_receive, link_speed, guid);
	if (!guid''')


def function(text, name):
    match = re.search(r'^static [^;\n]*\b' + name + r'\([^;]*?\)\n\{', text, re.M)
    assert match, name
    pos = text.index('{', match.start())
    depth, end = 1, pos + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[match.start():end]


# Source invariants assert observational-only changes, not just token presence.
unchanged = ['queue_iso_packet_per_buffer', 'queue_iso_buffer_fill',
             'handle_ir_buffer_fill', 'flush_ir_buffer_fill', 'copy_iso_headers',
             'context_tasklet', 'context_run', 'context_stop', 'context_append',
             'ohci_start_iso', 'ohci_flush_iso_completions']
for name in unchanged:
    assert function(source, name) == function(original, name), name
handler = function(source, 'handle_ir_packet_per_buffer')
assert handler.replace('struct descriptor *pd, *role_first = d;', 'struct descriptor *pd;').replace(
    '\n\tppb_role_observe(ctx, role_first, last);', '') == function(original, 'handle_ir_packet_per_buffer')
stop = function(source, 'ohci_stop_iso')
assert stop.replace('\n\tppb_role_stopped(ctx);', '') == function(original, 'ohci_stop_iso')
assert stop.index('context_stop(') < stop.index('tasklet_kill(') < stop.index('ppb_role_stopped(')
assert function(source, 'pci_probe').replace('\n\tppb_role_dma_info(ohci, "probe");', '').replace(
    '\n\tppb_role_probe_info(ohci, bus_options, max_receive, link_speed, guid);', '') == function(original, 'pci_probe')
lookup = function(source, 'ppb_role_descriptor_bus')
assert lookup.index('spin_lock_irqsave(') < lookup.index('list_for_each_entry(') < lookup.index('spin_unlock_irqrestore(')
assert 'static bool param_ppb_role_audit;' in source
assert 'kmap' not in helpers + stopped and 'dma_sync_' not in helpers + stopped
out = ROOT / 'artifacts/ts1f-ppb-role-audit'
out.mkdir(exist_ok=True)
(out / 'ohci.c').write_text(source)
(out / 'Makefile').write_text('obj-m += firewire-ohci.o\nfirewire-ohci-y := ohci.o\n')
manifest = {
    'base_sha256': BASE_SHA,
    'default_enabled': False,
    'parameter': 'ppb_role_audit',
    'sample_slots': [0, 1, 127, 4095, 8191, 11088],
    'max_descriptors_per_sample': 18,
    'unchanged_functions': unchanged,
    'handler_and_stop_original_after_removing_observation': True,
    'payload_reads_or_extra_dma_syncs': False,
    'dma_ops_info': 'presence/bypass only, not identity or bounce proof',
    'board_build_or_install_performed': False,
    'files': {name: {'sha256': hashlib.sha256((out / name).read_bytes()).hexdigest()}
              for name in ['ohci.c', 'Makefile']},
}
(out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
print(json.dumps(manifest, indent=2))
