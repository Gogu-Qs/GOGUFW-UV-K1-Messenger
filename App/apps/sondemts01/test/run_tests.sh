#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
cc -std=c11 -O2 -Wall -Wextra host_decmts01.c -o "$tmp/host_decmts01"
"$tmp/host_decmts01"
python3 ../gen_assets.py "$tmp/ui.bin" "$tmp/sondemts01_assets.h"
cc -std=c11 -O2 -Wall -Wextra -I"$tmp" host_app.c -o "$tmp/host_app"
"$tmp/host_app" "$tmp/ui.bin" "$@"
