#!/bin/bash
# A flat position-independent hook blob from one C file: build_blob.sh <name> (name.c -> name_blob.h, array name_blob).
# LLVM_BIN=<llvm bin dir>.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
N="$1"
LLVM_BIN="${LLVM_BIN:-$(dirname "$(command -v clang)")}"
B="$(mktemp -d)"
trap 'rm -rf "$B"' EXIT
printf 'SECTIONS { . = 0; .text : { KEEP(*(.text.entry)) *(.text .text.*) } /DISCARD/ : { *(.data*) *(.bss*) *(.comment) *(.note*) *(.eh_frame*) *(.llvm*) } }\n' > "$B/l.ld"
"$LLVM_BIN/clang" --target=x86_64-unknown-none-elf -O2 -fPIC -ffreestanding -fno-builtin -fno-stack-protector \
  -fno-jump-tables -mno-red-zone -mgeneral-regs-only -fno-asynchronous-unwind-tables -fno-unwind-tables \
  -I"$HERE" -c "$HERE/$N.c" -o "$B/o.o"
"$LLVM_BIN/ld.lld" -T "$B/l.ld" --no-pie -o "$B/o.elf" "$B/o.o" 2>&1 | grep -v 'cannot find entry' || true
"$LLVM_BIN/llvm-objcopy" -O binary --only-section=.text "$B/o.elf" "$B/o.bin"
if "$LLVM_BIN/llvm-readelf" -r "$B/o.o" | grep -E 'R_X86'; then echo "FAIL: relocations"; exit 1; fi
python3 - "$B/o.bin" "$HERE/${N}_blob.h" "$N" <<'PY'
import sys
b = open(sys.argv[1], 'rb').read(); n = sys.argv[3]
with open(sys.argv[2], 'w') as f:
    f.write(f"/* generated from {n}.c by build_blob.sh - do not edit */\n#pragma once\n")
    f.write(f"static const unsigned int {n}_blob_len = {len(b)};\nstatic const unsigned char {n}_blob[] = {{\n")
    for i in range(0, len(b), 16):
        f.write("  " + ", ".join(f"0x{x:02x}" for x in b[i:i+16]) + ",\n")
    f.write("};\n")
print(f"{n}: {len(b)} bytes")
PY
