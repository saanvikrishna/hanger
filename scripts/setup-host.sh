#!/usr/bin/env bash
set -euo pipefail

ARCH="$(uname -m)"
if [ "$ARCH" != "x86_64" ]; then
    echo "Unsupported architecture: $ARCH (expected x86_64)" >&2
    exit 1
fi

mkdir -p "$HOME/.local/bin"

if ! command -v firecracker >/dev/null 2>&1 && [ ! -x "$HOME/.local/bin/firecracker" ]; then
    echo "Installing Firecracker into $HOME/.local/bin..."
    release_url="https://github.com/firecracker-microvm/firecracker/releases"
    latest="$(basename "$(curl -fsSLI -o /dev/null -w '%{url_effective}' "${release_url}/latest")")"
    echo "Latest Firecracker release: ${latest}"
    tmpdir="$(mktemp -d)"
    trap 'rm -rf "$tmpdir"' EXIT
    curl -fsSL "${release_url}/download/${latest}/firecracker-${latest}-${ARCH}.tgz" | tar -xz -C "$tmpdir"
    cp "${tmpdir}/release-${latest}-${ARCH}/firecracker-${latest}-${ARCH}" "$HOME/.local/bin/firecracker"
    cp "${tmpdir}/release-${latest}-${ARCH}/jailer-${latest}-${ARCH}" "$HOME/.local/bin/jailer"
    chmod +x "$HOME/.local/bin/firecracker" "$HOME/.local/bin/jailer"
fi

echo "Firecracker: $("$HOME/.local/bin/firecracker" --version | head -n 1)"
echo "QEMU: $(qemu-system-x86_64 --version | head -n 1)"

if [ -r /dev/kvm ] && [ -w /dev/kvm ]; then
    echo "KVM: /dev/kvm is read/write accessible"
else
    echo "WARNING: /dev/kvm is not read/write accessible for user $(id -un)."
    echo "Run: sudo usermod -aG kvm $(id -un) && exit (then 'wsl --shutdown' in PowerShell)"
fi
