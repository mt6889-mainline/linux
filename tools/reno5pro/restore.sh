#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$ROOT"
sha256sum -c .work/device/original-boot.sha256
serial=$(cat .work/device/serial)
fb() { timeout 45 fastboot -s "$serial" "$@"; }
fb getvar product 2>&1 | grep -F 'product: k6889v1_64_k419'
fb getvar partition-size:boot 2>&1 | grep -F 'partition-size:boot: 2000000'
fb flash boot .work/device/original-boot.img
fb reboot
