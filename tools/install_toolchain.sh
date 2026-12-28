#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLCHAIN_ROOT="$ROOT/.toolchain"
TOOLCHAIN_DIR="$TOOLCHAIN_ROOT/xtensa-lx106-elf"
URL="https://dl.espressif.com/dl/xtensa-lx106-elf-linux64-1.22.0-100-ge567ec7-5.2.0.tar.gz"

if [ -x "$TOOLCHAIN_DIR/bin/xtensa-lx106-elf-gcc" ]; then
    echo "Toolchain already installed at $TOOLCHAIN_DIR"
    "$TOOLCHAIN_DIR/bin/xtensa-lx106-elf-gcc" --version | head -n 1
    exit 0
fi

tmpdir="$(mktemp -d)"
trap 'rm -rf "$tmpdir"' EXIT

echo "Downloading xtensa-lx106-elf toolchain..."
curl -fL --retry 3 --retry-delay 2 -o "$tmpdir/toolchain.tar.gz" "$URL"

mkdir -p "$TOOLCHAIN_ROOT"
tar -xzf "$tmpdir/toolchain.tar.gz" -C "$TOOLCHAIN_ROOT"

if [ ! -x "$TOOLCHAIN_DIR/bin/xtensa-lx106-elf-gcc" ]; then
    echo "Toolchain extraction did not produce $TOOLCHAIN_DIR/bin/xtensa-lx106-elf-gcc" >&2
    exit 1
fi

echo "Installed:"
"$TOOLCHAIN_DIR/bin/xtensa-lx106-elf-gcc" --version | head -n 1
