#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
variant=${1:-tx}
if [[ "$variant" == rx || "$variant" == diag ]]; then
    cd ../aprsmsgrx
    stem=aprsmsgrx
    name='APRS MSG RX'
    version=0.8
    caps=(--require cfgproxy)
    size_flags=(-fno-tree-sra -fno-forward-propagate)
    if [[ "$variant" == diag ]]; then
        stem=aprsmsgrx_diag
        name='APRS MSG DIAG'
        version=0.2
        source=aprsmsgrx_diag.c
    fi
else
    stem=aprsmsg
    name='APRS MSG TX'
    version=0.6
    caps=()
    size_flags=()
fi
app_vma=${APP_VMA:-0x20000280}
tool_prefix=${CROSS_COMPILE:-arm-none-eabi-}
if ! command -v "${tool_prefix}gcc" >/dev/null && [[ -x /opt/toolchain/bin/arm-none-eabi-gcc ]]; then
    tool_prefix=/opt/toolchain/bin/arm-none-eabi-
fi

python3 ../aprsmsg/gen_assets.py "${stem}_assets.bin" "$variant"
"${tool_prefix}gcc" -mcpu=cortex-m0plus -mthumb -Oz -flto -fno-inline-functions-called-once \
    -fno-jump-tables ${size_flags:+"${size_flags[@]}"} -std=gnu11 \
    -I../.. -ffreestanding -fno-builtin -ffunction-sections -fdata-sections -Wall -Wextra -Werror \
    -nostdlib -nostartfiles -T ../aprstx/app.ld -Wl,--defsym,APP_VMA="$app_vma" \
    -Wl,--gc-sections,-Map="${stem}.map",--build-id=none,--no-warn-rwx-segments \
    "${source:-${stem}_app.c}" -lgcc -o "${stem}.elf"
"${tool_prefix}objcopy" -O binary "${stem}.elf" "${stem}.bin"
python3 ../pack_app.py "${stem}.bin" "${name// /}.app" --name "$name" --ver "$version" \
    --api-min 3 --vma "$app_vma" --shortcut none ${caps:+"${caps[@]}"} --require gogu \
    --assets "${stem}_assets.bin"
