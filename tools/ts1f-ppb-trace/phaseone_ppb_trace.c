// SPDX-License-Identifier: GPL-2.0
/* Temporary, read-only VIA OHCI packet-per-buffer descriptor capture. */
#include <linux/build_bug.h>
#include <linux/dma-mapping.h>
#include <linux/ftrace.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/ptrace.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#define CAPACITY 24576
#define MAX_DESC 3

/* The exact 16-byte descriptor in the R414's active FireWire OHCI driver. */
struct ohci_desc {
	__le16 req_count, control;
	__le32 data_address, branch_address;
	__le16 res_count, transfer_status;
};

struct packet_snapshot {
	__le32 bus_header, timestamp;
	__le32 count;
	struct ohci_desc desc[MAX_DESC];
};

struct trace_header {
	__le32 magic, count, pending, invalid, other_context, dropped, record_size;
};

static struct packet_snapshot *packets;
static struct proc_dir_entry *entry;
static DEFINE_RAW_SPINLOCK(lock);
static const void *rx_context;
static u32 count, pending, invalid, other_context, dropped;
static bool record;
static unsigned long sync_return;
module_param(record, bool, 0600);
module_param(sync_return, ulong, 0400);
MODULE_PARM_DESC(record, "Record one PPB receive context; disable before reading /proc/phaseone_ppb_trace");
MODULE_PARM_DESC(sync_return, "Verified return PC of the active OHCI PPB payload sync call");

static void notrace trace_ppb(unsigned long ip, unsigned long parent_ip,
			      struct ftrace_ops *op, struct ftrace_regs *fregs)
{
	struct pt_regs *regs;
	const struct ohci_desc *first, *last;
	struct packet_snapshot *out;
	struct ohci_desc descriptors[MAX_DESC];
	const void *context;
	__le32 header[2];
	unsigned long flags;

	if (parent_ip != sync_return || !READ_ONCE(record))
		return;
	regs = ftrace_get_regs(fregs);
	if (!regs)
		return;
	/* R414 GUID module c9284009…: at PPB+0x70 return, the caller holds
	 * current payload descriptor in x19, context in x20, last in x21.
	 * ISO50 H25 queues one page-local 2048-byte payload per packet. */
	context = (const void *)regs->regs[20];
	last = (const struct ohci_desc *)regs->regs[21];

	raw_spin_lock_irqsave(&lock, flags);
	if (!READ_ONCE(record))
		goto unlock;
	if (!context || !last || !IS_ALIGNED((unsigned long)last, 16)) {
		invalid++;
		goto unlock;
	}
	if ((unsigned long)last != regs->regs[19]) {
		pending++;
		goto unlock;
	}
	first = last - 1;
	dma_rmb();
	if (copy_from_kernel_nofault(header, last + 1, sizeof(header)) ||
	    copy_from_kernel_nofault(descriptors, first, 2 * sizeof(*first)) ||
	    le16_to_cpu(descriptors[0].req_count) != 8 ||
	    le16_to_cpu(descriptors[0].control) != 0x2800 ||
	    le16_to_cpu(descriptors[1].req_count) != 2048 ||
	    (le16_to_cpu(descriptors[1].control) & ~0x30) != 0x380c ||
	    le32_to_cpu(descriptors[1].data_address) != regs_get_kernel_argument(regs, 1) ||
	    regs_get_kernel_argument(regs, 2) != 2048 ||
	    regs_get_kernel_argument(regs, 3) != DMA_FROM_DEVICE) {
		invalid++;
		goto unlock;
	}
	if (!rx_context)
		rx_context = context;
	if (rx_context != context) {
		other_context++;
		goto unlock;
	}
	if (count == CAPACITY) {
		dropped++;
		goto unlock;
	}

	out = &packets[count];
	out->timestamp = header[0];
	out->bus_header = header[1];
	out->count = cpu_to_le32(2);
	memcpy(out->desc, descriptors, 2 * sizeof(*first));
	count++;
unlock:
	raw_spin_unlock_irqrestore(&lock, flags);
}

static struct ftrace_ops ppb_ops = {
	.func = trace_ppb,
	.flags = FTRACE_OPS_FL_SAVE_REGS | FTRACE_OPS_FL_RECURSION,
};

static ssize_t trace_read(struct file *file, char __user *user, size_t size,
			  loff_t *offset)
{
	struct trace_header header;
	unsigned long flags;
	loff_t pos;
	ssize_t result;
	u32 captured;

	raw_spin_lock_irqsave(&lock, flags);
	if (READ_ONCE(record)) {
		raw_spin_unlock_irqrestore(&lock, flags);
		return -EBUSY;
	}
	captured = count;
	header = (struct trace_header) {
		.magic = cpu_to_le32(0x31425050),
		.count = cpu_to_le32(captured),
		.pending = cpu_to_le32(pending),
		.invalid = cpu_to_le32(invalid),
		.other_context = cpu_to_le32(other_context),
		.dropped = cpu_to_le32(dropped),
		.record_size = cpu_to_le32(sizeof(*packets)),
	};
	raw_spin_unlock_irqrestore(&lock, flags);

	if (*offset < sizeof(header))
		return simple_read_from_buffer(user, size, offset, &header, sizeof(header));
	pos = *offset - sizeof(header);
	result = simple_read_from_buffer(user, size, &pos, packets,
					 captured * sizeof(*packets));
	if (result > 0)
		*offset += result;
	return result;
}

static const struct proc_ops trace_ops = {
	.proc_read = trace_read,
};

static int __init ppb_trace_init(void)
{
	unsigned char target[] = "dma_sync_single_for_cpu";
	int error;

	BUILD_BUG_ON(sizeof(struct ohci_desc) != 16);
	BUILD_BUG_ON(offsetof(struct ohci_desc, res_count) != 12);
	BUILD_BUG_ON(sizeof(struct packet_snapshot) != 60);
	if (!sync_return || !IS_ALIGNED(sync_return, 4))
		return -EINVAL;
	packets = kvcalloc(CAPACITY, sizeof(*packets), GFP_KERNEL);
	if (!packets)
		return -ENOMEM;
	entry = proc_create("phaseone_ppb_trace", 0400, NULL, &trace_ops);
	if (!entry) {
		error = -ENOMEM;
		goto free_packets;
	}
	error = ftrace_set_filter(&ppb_ops, target, sizeof(target) - 1, 1);
	if (error)
		goto remove_entry;
	error = register_ftrace_function(&ppb_ops);
	if (!error)
		return 0;
	ftrace_free_filter(&ppb_ops);
remove_entry:
	proc_remove(entry);
free_packets:
	kvfree(packets);
	return error;
}

static void __exit ppb_trace_exit(void)
{
	unregister_ftrace_function(&ppb_ops);
	ftrace_free_filter(&ppb_ops);
	proc_remove(entry);
	kvfree(packets);
}

module_init(ppb_trace_init);
module_exit(ppb_trace_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only FireWire OHCI PPB descriptor recording for R414");
