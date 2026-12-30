#!/bin/bash
# 编译 CN2710 引导块 bootloader（0x0000-0x07FF，WRTB=ON）
# 用法：./build.sh [输出hex路径]
# 默认输出名中的版本号自动取自 src/bootloader.c 的 BOOT_VERSION
# 环境变量：XC8=xc8-cc 路径；DFP=PIC18F-Q_DFP 的 xc8 目录（可选）
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
XC8="${XC8:-xc8-cc}"
DFP="${DFP:-}"

BOOT_VERSION="$(awk -v key="BOOT_VERSION" '$1=="#define" && $2==key { split($0, a, "\""); print a[2]; exit }' "$HERE/src/bootloader.c")"
if [ -z "$BOOT_VERSION" ]; then
    echo "无法从 src/bootloader.c 解析 BOOT_VERSION" >&2
    exit 1
fi
DEFAULT_OUT="$HERE/firmware/aimika_bootloader_v${BOOT_VERSION}.hex"

if [ "${1:-}" = "-h" ] || [ "${1:-}" = "--help" ]; then
    cat <<EOF
用法: ./build.sh [输出hex路径]

编译 CN2710 引导块 bootloader（0x0000-0x07FF，WRTB=ON）
  无参数        编译当前项目到 firmware/aimika_bootloader_v${BOOT_VERSION}.hex
  [输出hex路径]  指定输出文件
  -h, --help    显示本帮助

默认 hex 名中的版本号取自 src/bootloader.c 的 BOOT_VERSION。
环境变量: XC8=/path/to/xc8-cc DFP=/path/to/PIC18F-Q_DFP/1.31.492/xc8
EOF
    exit 0
fi

OUT="${1:-$DEFAULT_OUT}"

if ! command -v "$XC8" >/dev/null 2>&1 && [ ! -f "$XC8" ]; then
    echo "找不到 XC8 编译器：$XC8" >&2
    echo "请安装 MPLAB XC8 v4.00（含 PIC18F-Q_DFP 1.31.492），或设置 XC8=/path/to/xc8-cc" >&2
    exit 1
fi

# 解析器件支持包（DFP）：优先环境变量 DFP；否则自动查找本机 PIC18F-Q_DFP 最新版本
if [ -z "$DFP" ]; then
    for base in \
        "$HOME/.mchp_packs/Microchip/PIC18F-Q_DFP" \
        /Applications/microchip/mplabx/v*/packs/Microchip/PIC18F-Q_DFP \
        /Applications/microchip/xc8/v*/packs/Microchip/PIC18F-Q_DFP; do
        [ -d "$base" ] || continue
        latest="$(ls -1d "$base"/*/xc8 2>/dev/null | sort -V | tail -n 1)"
        if [ -n "$latest" ] && [ -d "$latest" ]; then
            DFP="$latest"
            break
        fi
    done
fi
if [ -z "$DFP" ] || [ ! -d "$DFP" ]; then
    echo "找不到 PIC18F-Q_DFP（器件支持包）：" >&2
    echo "请安装 PIC18F-Q_DFP，或设置环境变量 DFP=/path/to/PIC18F-Q_DFP/<版本>/xc8" >&2
    exit 1
fi
DFP_OPT=(-mdfp="$DFP")

"$XC8" -mcpu=18F27Q10 ${DFP_OPT[@]+"${DFP_OPT[@]}"} -Os \
    "$HERE/src/bootloader.c" "$HERE/src/vectors.s" -o "$OUT"

echo "生成: $OUT"
ls -l "$OUT"
