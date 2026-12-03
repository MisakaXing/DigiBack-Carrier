"""Independent successful PPB/BF audit and grayscale overview (no color rendering)."""
import argparse
import hashlib
import json
from pathlib import Path

import numpy as np
from PIL import Image

p = argparse.ArgumentParser()
p.add_argument("capture", type=Path)
a = p.parse_args()
d = a.capture
result = json.loads((d / "result.json").read_text())
camera = result["camera"]
frame = result["frame"]
rx_mode = result["rx_mode"]
assert rx_mode in ("ppb", "buffer-fill")
assert result["iso_header_bytes"] == (8 if rx_mode == "ppb" else 0)
assert result["cleanup_ok"] and frame["transport_complete"]
wire = (d / "iso-payload.bin").read_bytes()
sensor = (d / "sensor.u16be.raw").read_bytes()
dma = (d / "dma-stopped.bin").read_bytes()
packets = [json.loads(line) for line in (d / "packets.jsonl").read_text().splitlines()]
assert len(sensor) == camera["sensor_bytes"]
assert len(wire) == len(packets) * 4096
body = bytearray()
statuses = {}
used_dma = 0
for i, packet in enumerate(packets):
    payload = wire[i * 4096:(i + 1) * 4096]
    assert packet["slot"] == i and packet["payload_bytes"] == 4096
    tagseq = int.from_bytes(payload[:4], "big")
    assert tagseq == 0x40000000 | (i + 1)
    assert packet["private_header"] == tagseq
    if rx_mode == "ppb":
        assert dma[i * 4096:(i + 1) * 4096] == payload
        used_dma += 4096
    else:
        header = int.from_bytes(dma[used_dma:used_dma + 4], "little")
        assert header >> 16 == 4096
        assert (header >> 8) & 63 == 0 and (header >> 4) & 15 == 10
        assert dma[used_dma + 4:used_dma + 4100] == payload
        trailer = int.from_bytes(dma[used_dma + 4100:used_dma + 4104], "little")
        status = trailer >> 16
        assert status & 31 == 0x11 and status & (1 << 11) == 0
        assert (status >> 5) & 7 == 2
        statuses[hex(status)] = statuses.get(hex(status), 0) + 1
        used_dma += 4104
    body.extend(payload[4:])
assert bytes(body[:len(sensor)]) == sensor
assert all(x == 0xA5 for x in dma[used_dma:])
assert hashlib.sha256(wire).hexdigest() == frame["wire_sha256"]
assert hashlib.sha256(sensor).hexdigest() == frame["sensor_sha256"]
pixels = np.frombuffer(sensor, dtype=">u2").reshape(camera["height"], camera["width"])
percentiles = np.percentile(pixels, [0, 1, 50, 99, 100]).tolist()
# Average each Bayer 2x2 cell for a neutral diagnostic overview; not a developed JPEG.
half = pixels.astype(np.float32).reshape(camera["height"] // 2, 2,
                                        camera["width"] // 2, 2).mean(axis=(1, 3))
lo, hi = np.percentile(half, [1, 99.5])
overview = (np.clip((half - lo) / max(1.0, hi - lo), 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)
im = Image.fromarray(overview)
im.thumbnail((1000, 1000))
im.save(d / "sensor-grayscale-overview.png")
audit = {
    "rx_mode": rx_mode,
    "bf_status16_histogram": statuses,
    "independent_packet_dma_sensor_match": True,
    "packet_count": len(packets),
    "sequence_contiguous": True,
    "unused_dma_sentinel_intact": True,
    "sensor_bytes": len(sensor),
    "sensor_sha256": hashlib.sha256(sensor).hexdigest(),
    "nonzero_u16": int(np.count_nonzero(pixels)),
    "total_u16": int(pixels.size),
    "u16_percentiles_0_1_50_99_100": percentiles,
    "mean_u16": float(pixels.mean()),
    "counter_before": result["counter_before"],
    "counter_after": result["counter_after"],
    "overview": "2x2 sensor average; percentile stretch and gamma; no WB, color, calibration or defect correction",
}
(d / "mac-independent-audit.json").write_text(json.dumps(audit, indent=2) + "\n")
print(json.dumps(audit, indent=2))
