#!/bin/bash
# Build the any-game loaders and the resident auto-launcher (native/any):
#   anyfg.elf        the loader sent by hand (learned games only)
#   anyfg-auto.elf   the same loader built with ANY_AUTO: learns a new game itself (anyprobe), quiet, one game a run
#   anyauto.elf      the resident launcher with anyfg-auto.elf embedded: sent once, arms each game launch
# The module (b_any.sh) and the registration hook (build_reghook_any.sh) are built first.
#   PS5_PAYLOAD_SDK=<sdk dir>  (default: ../../toolchain/ps5-payload-sdk)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SDK=${PS5_PAYLOAD_SDK:-$HERE/../../toolchain/ps5-payload-sdk}
CC="$SDK/bin/prospero-clang"
FLAGS="-Wall -Wextra -Werror -O2 -DM3B3C_EMBED_DLL=0 -I$HERE -I$HERE/../m2r -I$HERE/../m3b3 -I$HERE/../m3b2"
PARTS="$HERE/part_m2inj.c $HERE/part_m3b3c.c $HERE/../m3b3/vk_blob.o"
cd "$HERE"
rm -f anyfg.elf anyfg-auto.elf anyauto.elf
"$CC" $FLAGS -o anyfg.elf anyfg.c $PARTS 2>&1 | grep -v 'no version information' || true
test -s anyfg.elf || { echo "BUILD FAILED: anyfg.elf"; exit 1; }
"$CC" $FLAGS -DANY_AUTO=1 -o anyfg-auto.elf anyfg.c part_anyprobe.c $PARTS 2>&1 | grep -v 'no version information' || true
test -s anyfg-auto.elf || { echo "BUILD FAILED: anyfg-auto.elf"; exit 1; }
# .incbin takes the path inside a string literal: a copy at a path without spaces
B=/tmp/ps5-fg-anyauto; mkdir -p "$B"; cp anyfg-auto.elf "$B/payload.elf"
"$CC" -Wall -Wextra -Werror -O2 -I"$HERE" -DPAYLOAD_ELF="\"$B/payload.elf\"" -o anyauto.elf anyauto.c 2>&1 \
  | grep -v 'no version information' || true
test -s anyauto.elf || { echo "BUILD FAILED: anyauto.elf"; exit 1; }
for f in anyfg.elf anyfg-auto.elf anyauto.elf; do
  echo "$f $(sha256sum "$f" | cut -c1-8) ($(stat -c %s "$f") bytes)"
done
