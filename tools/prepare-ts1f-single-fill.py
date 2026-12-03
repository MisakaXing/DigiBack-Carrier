#!/usr/bin/env python3
"""Materialize a default-off, isolated single-channel payload-only RX trial.

Uses the retained RX-snapshot source, never edits the production source/module.
The opt-in changes the payload layout of the existing MC completion transport;
it is a private diagnostic contract, not a new standard Linux cdev ABI.
"""
import hashlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BASE = ROOT / 'artifacts/ts1f-rx-snapshot/ohci.c'
EXPECTED = 'e42cbeb5453f5c965c5d0abe7ea5965dae4c3d5837375426aafa13d75d428d6d'
assert hashlib.sha256(BASE.read_bytes()).hexdigest() == EXPECTED
s = BASE.read_text()

def change(old, new):
    global s
    assert s.count(old) == 1, f'Anchor mismatch: {old[:100]}'
    s = s.replace(old, new)

change('\tstruct rx_snapshot_record rx_snapshot;\n};',
       '\tstruct rx_snapshot_record rx_snapshot;\n\tbool scbf_mode;\n};')
change('static bool param_rx_snapshot;', '''/* PRIVATE trial ABI. Never enable for an ordinary MC consumer. */
static bool param_scbf;
module_param_named(scbf, param_scbf, bool, 0444);
MODULE_PARM_DESC(scbf, "Default-off VT6315N single-channel payload-only buffer-fill; diagnostic MC ABI only");
static char *param_scbf_abi = "p1-scbf-payload-v1";
module_param_named(scbf_abi, param_scbf_abi, charp, 0444);
MODULE_PARM_DESC(scbf_abi, "Private payload-only completion layout identity; requires scbf=Y");

static bool param_rx_snapshot;''')
change('''	int index, ret = -EBUSY;

	spin_lock_irq(&ohci->lock);''', '''	int index, ret = -EBUSY;
	struct pci_dev *pdev = to_pci_dev(card->device);

	/* Fail rather than silently use a different layout on another adapter. */
	if (param_scbf && type == FW_ISO_CONTEXT_RECEIVE_MULTICHANNEL &&
	    (pdev->vendor != PCI_VENDOR_ID_VIA ||
	     pdev->device != PCI_DEVICE_ID_VIA_VT6315))
		return ERR_PTR(-ENODEV);
	spin_lock_irq(&ohci->lock);''')
change('''	memset(ctx, 0, sizeof(*ctx));
	ctx->header_length = 0;''', '''	memset(ctx, 0, sizeof(*ctx));
	ctx->scbf_mode = param_scbf && type == FW_ISO_CONTEXT_RECEIVE_MULTICHANNEL;
	ctx->header_length = 0;''')
change('''	if (type == FW_ISO_CONTEXT_RECEIVE_MULTICHANNEL) {
		set_multichannel_mask(ohci, 0);
		ctx->mc_completed = 0;
	}''', '''	if (type == FW_ISO_CONTEXT_RECEIVE_MULTICHANNEL) {
		if (ctx->scbf_mode)
			ohci->mc_channels = 0;
		else
			set_multichannel_mask(ohci, 0);
		ctx->mc_completed = 0;
	}''')
change('''	if (!param_rx_snapshot || ctx->base.type != FW_ISO_CONTEXT_RECEIVE ||
	    ctx->context.running)''', '''	if (!param_rx_snapshot ||
	    (ctx->base.type != FW_ISO_CONTEXT_RECEIVE && !ctx->scbf_mode) ||
	    ctx->context.running)''')
change('''	case FW_ISO_CONTEXT_RECEIVE_MULTICHANNEL:
		control |= IR_CONTEXT_BUFFER_FILL|IR_CONTEXT_MULTI_CHANNEL_MODE;
		fallthrough;''', '''	case FW_ISO_CONTEXT_RECEIVE_MULTICHANNEL:
		if (ctx->scbf_mode) {
			if (!ohci->mc_channels ||
			    (ohci->mc_channels & (ohci->mc_channels - 1)))
				return -EINVAL;
			/* Payload only, single channel: no HEADER/MULTI/DUAL bits. */
			control = IR_CONTEXT_BUFFER_FILL;
		} else {
			control |= IR_CONTEXT_BUFFER_FILL|IR_CONTEXT_MULTI_CHANNEL_MODE;
		}
		fallthrough;''')
change('''	u32 control = IR_CONTEXT_ISOCH_HEADER, match;
	int index;

	/* the controller cannot start without any queued packets */''', '''	u32 control = IR_CONTEXT_ISOCH_HEADER, match;
	int index;

	/* Never replace a live DMA program or mode; PM resume can have RUN clear. */
	if (ctx->scbf_mode &&
	    (reg_read(ohci, CONTROL_SET(ctx->context.regs)) & (CONTEXT_RUN | CONTEXT_ACTIVE)))
		return -EBUSY;
	/* the controller cannot start without any queued packets */''')
change('''		match = (tags << 28) | (sync << 8) | ctx->base.channel;
		if (cycle >= 0) {''', '''		match = (tags << 28) | (sync << 8) |
			(ctx->scbf_mode ? __ffs64(ohci->mc_channels) : ctx->base.channel);
		if (cycle >= 0) {''')
change('''		rx_snapshot_start(ctx);
		context_run(&ctx->context, control);''', '''		rx_snapshot_start(ctx);
		context_run(&ctx->context, control);
		if (ctx->scbf_mode)
			ohci_notice(ohci, "SCBF ABI=p1-scbf-payload-v1 regs=%x control=%08x match=%08x cmd=%08x gen=%u\\n",
				ctx->context.regs,
				reg_read(ohci, CONTROL_SET(ctx->context.regs)),
				reg_read(ohci, CONTEXT_MATCH(ctx->context.regs)),
				reg_read(ohci, COMMAND_PTR(ctx->context.regs)), ohci->generation);''')
change('''	if (param_rx_snapshot && base->type == FW_ISO_CONTEXT_RECEIVE) {''', '''	if (param_rx_snapshot &&
	    (base->type == FW_ISO_CONTEXT_RECEIVE || ctx->scbf_mode)) {''')
change('''static int ohci_set_iso_channels(struct fw_iso_context *base, u64 *channels)
{
	struct fw_ohci *ohci = fw_ohci(base->card);''', '''static int ohci_set_iso_channels(struct fw_iso_context *base, u64 *channels)
{
	struct iso_context *ctx = container_of(base, struct iso_context, base);
	struct fw_ohci *ohci = fw_ohci(base->card);''')
change('''		/* Don't allow multichannel to grab other contexts' channels. */
		if (~ohci->ir_context_channels & ~ohci->mc_channels & *channels) {''', '''		/* No in-flight channel mutation; require exactly one channel. */
		if (ctx->scbf_mode && ctx->context.running) {
			ret = -EBUSY;
		} else if (ctx->scbf_mode &&
			   (!*channels || (*channels & (*channels - 1)))) {
			ret = -EINVAL;
		/* Don't allow multichannel to grab other contexts' channels. */
		} else if (~ohci->ir_context_channels & ~ohci->mc_channels & *channels) {''')
change('''			set_multichannel_mask(ohci, *channels);
			ret = 0;''', '''			if (ctx->scbf_mode) {
				/* Reserve the actual match channel against ordinary RX. */
				ohci->ir_context_channels |= ohci->mc_channels;
				ohci->ir_context_channels &= ~*channels;
				ohci->mc_channels = *channels;
			} else {
				set_multichannel_mask(ohci, *channels);
			}
			ret = 0;''')

out = ROOT / 'artifacts/ts1f-single-fill'
out.mkdir(parents=True, exist_ok=True)
(out / 'ohci.c').write_text(s)
(out / 'Makefile').write_text('obj-m += firewire-ohci.o\nfirewire-ohci-y := ohci.o\n')
print(hashlib.sha256(s.encode()).hexdigest(), out / 'ohci.c')
print('Generated only; default off. No compile, deployment, driver load or reboot.')
