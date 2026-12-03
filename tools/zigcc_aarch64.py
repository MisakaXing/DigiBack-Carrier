import os
import sys
from pathlib import Path

root = Path(__file__).resolve().parent.parent
arguments = ["--target=aarch64-linux-musl" if value == "--target=aarch64-unknown-linux-musl" else value
             for value in sys.argv[1:]]
zig = str(root / ".toolchains/zig/ziglang/zig")
os.execv(zig, [zig, "cc", "-target", "aarch64-linux-musl", *arguments])
