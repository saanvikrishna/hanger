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

echo "Building HANGAR QNX drivers (hangar-blk, hangar-net, hangar-agent, hangar-ser)..."
make qnx-drivers

mkdir -p build
python3 -c 'import pathlib; p=pathlib.Path("build/bootinfo.dat"); p.write_bytes(b"HANGBOOT" + b"\x00"*1016)'

echo "Compiling HANGAR QNX 8.0 security policy (secpol)..."
secpolcompile -m -o build/secpol.bin bsp/hangar.secpol

echo "Building HANGAR QNX 8.0 microVM IFS..."
make qnx-ifs

echo "Done: build/hangar-microvm.ifs"
