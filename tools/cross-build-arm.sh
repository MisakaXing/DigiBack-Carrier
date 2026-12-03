#!/bin/sh
# Optional local macOS -> ARM64 Linux CLI build, using project-local toolchains.
# Qt is built natively on the board; this script only builds the Rust/C CLI.
set -eu
project_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$project_dir"
export RUSTUP_HOME="$project_dir/.toolchains/rustup"
export CARGO_HOME="$project_dir/.toolchains/cargo"
export ZIG_GLOBAL_CACHE_DIR="$project_dir/.toolchains/zig-global-cache"
export ZIG_LOCAL_CACHE_DIR="$project_dir/.toolchains/zig-local-cache"
export CC_aarch64_unknown_linux_musl="$project_dir/tools/zigcc-aarch64"
export AR_aarch64_unknown_linux_musl="$project_dir/.toolchains/zig/ziglang/zig ar --format=gnu"
export RANLIB_aarch64_unknown_linux_musl="$project_dir/.toolchains/zig/ziglang/zig ar s"
rust_host=$("$CARGO_HOME/bin/rustc" -vV | sed -n 's/^host: //p')
rust_sysroot=$("$CARGO_HOME/bin/rustc" --print sysroot)
export CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_LINKER="$rust_sysroot/lib/rustlib/$rust_host/bin/rust-lld"
# Use Rust's LLD to retain its Cortex A53 erratum workaround. Zig's bundled
# linker at the tested version does not accept that linker switch.
export RUSTFLAGS="-C linker-flavor=ld.lld"
"$CARGO_HOME/bin/cargo" build --release --target aarch64-unknown-linux-musl --locked
