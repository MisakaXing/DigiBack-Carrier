#!/usr/bin/env python3
"""Correlate one OHCI descriptor trace with a formal backend capture."""
import argparse
from collections import Counter
import json
from pathlib import Path
import struct


HEADER = struct.Struct("<7I")
PACKET = struct.Struct("<3I")
DESCRIPTOR = struct.Struct("<HHIIHH")
RECORD_SIZE = PACKET.size + 3 * DESCRIPTOR.size
EVENTS = {
    0x00: "evt_no_status",
    0x02: "evt_long_packet",
    0x04: "evt_underrun",
    0x05: "evt_overrun",
    0x06: "evt_descriptor_read",
    0x07: "evt_data_read",
    0x08: "evt_data_write",
    0x09: "evt_bus_reset",
    0x0A: "evt_timeout",
    0x0F: "evt_flushed",
    0x11: "ack_complete",
    0x1D: "ack_data_error",
    0x1E: "ack_type_error",
}


def read_trace(path):
    raw = path.read_bytes()
    magic, count, pending, invalid, other, dropped, record_size = HEADER.unpack_from(raw)
    if magic != 0x31425050 or record_size != RECORD_SIZE or len(raw) != HEADER.size + count * RECORD_SIZE:
        raise ValueError("Unknown or truncated descriptor trace")
    summary = dict(count=count, pending=pending, invalid=invalid, other_context=other, dropped=dropped)
    rows = []
    for index in range(count):
        start = HEADER.size + index * RECORD_SIZE
        header, timestamp, size = PACKET.unpack_from(raw, start)
        if size not in (2, 3):
            raise ValueError(f"Unexpected descriptor count {size} at slot {index}")
        descriptors = []
        for number in range(size):
            offset = start + PACKET.size + number * DESCRIPTOR.size
            requested, control, address, branch, residual, status = DESCRIPTOR.unpack_from(raw, offset)
            event = status & 31
            descriptors.append(dict(
                role="header" if number == 0 else "payload",
                requested=requested, residual=residual, status=f"0x{status:04x}",
                event=EVENTS.get(event, f"0x{event:02x}"), control=f"0x{control:04x}",
                dma_address=f"0x{address:08x}", branch=f"0x{branch:08x}",
            ))
        rows.append(dict(slot=index, header=header, timestamp=timestamp, wire_length=header >> 16,
                         descriptors=descriptors))
    return summary, rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--bad-slot", type=int)
    args = parser.parse_args()
    summary, rows = read_trace(args.trace)
    if any(summary[k] for k in ("invalid", "other_context", "dropped")):
        raise ValueError(f"Trace is ambiguous: {summary}")
    with (args.capture / "packets.jsonl").open() as stream:
        logged = [json.loads(line)["meta"] for line in stream]
    if not logged or len(logged) > len(rows):
        raise ValueError(f"Missing packet records: backend={len(logged)}, trace={len(rows)}")
    for index, (packet, snapshot) in enumerate(zip(logged, rows)):
        if any(packet[k] != snapshot[k] for k in ("slot", "header", "timestamp")):
            raise ValueError(f"Descriptor trace does not match backend at slot {index}")

    baseline = Counter((d["role"], d["requested"], d["residual"], d["status"], d["event"])
                       for packet in rows[:len(logged)] for d in packet["descriptors"])
    report = dict(trace=summary, matched_backend_packet_count=len(logged),
                  baseline=[dict(role=k[0], requested=k[1], residual=k[2], status=k[3],
                                 event=k[4], count=n) for k, n in sorted(baseline.items())])
    if args.bad_slot is not None:
        slot = args.bad_slot
        if slot != len(logged) or slot >= len(rows):
            raise ValueError(f"Fault slot {slot} does not immediately follow the verified packet prefix")
        report["fault"] = rows[slot]
        report["neighbors"] = rows[max(0, slot - 2):slot] + rows[slot + 1:slot + 3]
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
