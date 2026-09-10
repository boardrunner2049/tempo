#!/usr/bin/env bash
# Build the mailbox RLC demo firmware.
#
#   ./build.sh                       # -> ../../binaries/rlc_mailbox.elf
#   OUT_DIR=/somewhere ./build.sh
#
# Needs arm-none-eabi-gcc on PATH. On this machine it lives in
#   /data/arm-gnu-toolchain-13.3.rel1-x86_64-arm-none-eabi/bin
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
out=${OUT_DIR:-"$here/../../binaries"}
cc=${CC:-arm-none-eabi-gcc}

if ! command -v "$cc" >/dev/null; then
    echo "error: $cc not found. Put the ARM toolchain's bin/ on PATH, or set CC." >&2
    exit 1
fi

mkdir -p "$out"
"$cc" \
    -mcpu=cortex-m3 -mthumb \
    -g3 -O1 -ffreestanding -fdata-sections -ffunction-sections -nostdlib \
    -Wall -Wextra \
    "$here/main.c" \
    -Wl,--gc-sections -Wl,-T,"$here/rlc_mailbox.ld" \
    -Wl,-Map,"$out/rlc_mailbox.map" -lgcc \
    -o "$out/rlc_mailbox.elf"

echo "Built $out/rlc_mailbox.elf"
