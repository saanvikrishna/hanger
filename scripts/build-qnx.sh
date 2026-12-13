#!/usr/bin/env bash
set -euo pipefail

# One-command QNX 8.0 build script for HANGAR
# Usage: QNX_SDP=/path/to/qnx800 ./scripts/build-qnx.sh

QNX_SDP="${QNX_SDP:-$HOME/qnx800}"
if [ ! -f "$QNX_SDP/qnxsdp-env.sh" ]; then
    echo "Error: qnxsdp-env.sh not found at $QNX_SDP/qnxsdp-env.sh" >&2
    echo "Set QNX_SDP=/path/to/qnx800 and re-run." >&2
    exit 1
fi

# shellcheck disable=SC1091
source "$QNX_SDP/qnxsdp-env.sh"

echo "Building HANGAR QNX drivers (hangar-blk, devs-vtnet_mmio.so, hangar-agent, hangar-ser)..."
make qnx-drivers

mkdir -p build
# bootinfo.dat template: signature + "HBI1" version word; the PVH shim patches
# it with the per-instance hangar.id and virtio_mmio.device= cmdline.
python3 -c 'import pathlib,struct; pathlib.Path("build/bootinfo.dat").write_bytes(b"HANG" + b"BOOT" + struct.pack("<I", 0x31494248) + b"\x00"*1012)'

echo "Compiling HANGAR QNX 8.0 security policy (secpol)..."
secpolcompile -m -o build/secpol.bin bsp/hangar.secpol

echo "Building HANGAR QNX 8.0 microVM IFS..."
make qnx-ifs

echo "Done: build/hangar-microvm.ifs"
