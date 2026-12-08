#!/bin/bash
# Compile anyguard.comp to SPIR-V and write anyguard_spv.h (g_anyguard_spv / g_anyguard_spv_words). GLSLANG=<glslang binary>.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
G="${GLSLANG:-glslangValidator}"
work_dir="$(mktemp -d)"
trap 'rm -rf "$work_dir"' EXIT
"$G" -V --target-env vulkan1.1 -o "$work_dir/anyguard.spv" "$HERE/anyguard.comp" > "$work_dir/log" || { cat "$work_dir/log"; exit 1; }
python3 - "$work_dir/anyguard.spv" "$HERE/anyguard_spv.h" <<'PY'
import struct, sys
b = open(sys.argv[1], 'rb').read()
w = struct.unpack('<%dI' % (len(b) // 4), b)
with open(sys.argv[2], 'w') as f:
    f.write("/* generated from anyguard.comp (glslang -V --target-env vulkan1.1) - do not edit */\n#pragma once\n#include <stdint.h>\n")
    f.write(f"static const uint32_t g_anyguard_spv_words = {len(w)};\nstatic const uint32_t g_anyguard_spv[] = {{\n")
    for i in range(0, len(w), 8):
        f.write("  " + ", ".join(f"0x{x:08x}" for x in w[i:i+8]) + ",\n")
    f.write("};\n")
print(f"anyguard: {len(w)} words")
PY
