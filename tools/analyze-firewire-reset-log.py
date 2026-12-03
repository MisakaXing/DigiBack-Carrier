#!/usr/bin/env python3
"""Offline self-ID/reset timeline; no device access and no inferred reset owner."""
import argparse
import hashlib
import json
import re
from pathlib import Path


def analyze(path, start, end):
    data = path.read_bytes()
    events = []
    group = None
    for number, line in enumerate(data.decode(errors="replace").splitlines(), 1):
        match = re.match(r"\[\s*(\d+\.\d+)\] (.*)", line)
        if not match:
            continue
        timestamp, body = float(match[1]), match[2]
        if timestamp < start or timestamp > end or "firewire" not in body:
            continue
        base = {"seconds": timestamp, "source_line": number, "text": body}
        header = re.search(r"(\d+) selfIDs, generation (\d+), local node ID ([0-9a-f]+)", body)
        sid = re.search(r"selfID 0: ([0-9a-f]{8})", body)
        if header:
            group = dict(base, kind="self_ids", generation=int(header[2]),
                         expected_quadlets=int(header[1]), local_node_id=header[3], nodes=[])
            events.append(group)
        elif sid:
            word = int(sid[1], 16)
            node = dict(base, word=sid[1], phy_id=(word >> 24) & 63,
                        link_on=bool(word & (1 << 22)), gap_count=(word >> 16) & 63,
                        speed_enum=(word >> 14) & 3, contender=bool(word & (1 << 11)),
                        initiated_reset_bit=bool(word & 2),
                        ports=[(word >> shift) & 3 for shift in (6, 4, 2)])
            if group is None:
                events.append(dict(node, kind="orphan_self_id"))
            else:
                node["is_local"] = node["phy_id"] == (int(group["local_node_id"], 16) & 63)
                group["nodes"].append(node)
        elif "evt_bus_reset" in body:
            events.append(dict(base, kind="reset_event"))
            group = None
        elif "phy config:" in body:
            events.append(dict(base, kind="host_phy_configuration"))
        elif re.search(r"AT .*PHY ", body):
            events.append(dict(base, kind="host_phy_packet"))
        elif "QW req" in body:
            events.append(dict(base, kind="async_quadlet_write"))
    for event in events:
        if event["kind"] == "self_ids":
            event["gap_counts"] = sorted({n["gap_count"] for n in event["nodes"]})
            event["initiator_phy_ids"] = [n["phy_id"] for n in event["nodes"] if n["initiated_reset_bit"]]
    return {"source": str(path), "source_sha256": hashlib.sha256(data).hexdigest(),
            "window_seconds": [start, end],
            "limitations": ["Monotonic timestamps are comparable only within the same boot.",
                            "Self-ID initiator bits are observations, not a complete causal attribution.",
                            "Missing log entries do not prove absence of a host PHY-register write.",
                            "Only base self-ID packets are decoded; extended packets are not decoded."],
            "events": events}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--start", type=float, required=True)
    parser.add_argument("--end", type=float, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.end < args.start:
        parser.error("end must not precede start")
    args.output.write_text(json.dumps(analyze(args.log, args.start, args.end), indent=2) + "\n")
