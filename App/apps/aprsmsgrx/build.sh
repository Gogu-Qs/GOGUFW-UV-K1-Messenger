#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
bash ../aprsmsg/build.sh rx
