#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$ROOT"
lib=linux-7.4/scripts/dtc/libfdt
src=linux-7.4/arch/arm64/kernel/reno5pro.c
build=.work/kernel
cmp "$build/arch/arm64/boot/dts/mediatek/mt6885-oppo-reno5pro.dtb" \
    "$build/arch/arm64/kernel/reno5pro-board.dtb"
{
cat <<'C'
#include <libfdt.h>
#include <stdio.h>
#include <errno.h>
#include <assert.h>
#include <stdint.h>
#include <endian.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
static uint32_t get_unaligned_le32(const void *p) {
    uint32_t n;
    memcpy(&n, p, sizeof(n));
    return le32toh(n);
}
#define __init
#define __initdata
#define __aligned(n) __attribute__((aligned(n)))
#define SZ_64K 65536
#define pr_info printf
#define pr_err printf
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint8_t u8;
#define __dtb_reno5pro_board_begin _binary_reno5pro_board_dtb_start
C
sed -n '/^extern const unsigned char/,$p' "$src"
cat <<'C'
int main(void) {
    static unsigned char lk[2097152], orig[2097152];
    int n = fread(lk, 1, sizeof(lk), stdin);
    assert(!fdt_check_header(lk) && fdt_totalsize(lk) <= n);
    memcpy(orig, lk, n);
    reno5pro_fixup_fdt(lk);
    assert(!fdt_check_header(lk) && fdt_totalsize(lk) <= n);
    assert(!fdt_node_check_compatible(lk, 0, "oppo,cph2201"));
    int r = fdt_path_offset(orig, "/reserved-memory"), count=0, node;
    int dst = fdt_path_offset(lk, "/reserved-memory");
    fdt_for_each_subnode(node, orig, r) {
        int a, b;
        const void *p = fdt_getprop(orig, node, "reg", &a);
        if (!p) continue;
        int j = fdt_subnode_offset(lk, dst, fdt_get_name(orig, node, NULL));
        const void *q = fdt_getprop(lk, j, "reg", &b);
        assert(q && a == b && !memcmp(p,q,a));
        if (fdt_getprop(orig, node, "no-map", NULL)) assert(fdt_getprop(lk,j,"no-map",NULL));
        count++;
    }
    for (int i=0; i<3; i++) {
        const char *name = i==0 ? "reg" : (i==1 ? "linux,initrd-start" : "linux,initrd-end");
        int a,b;
        const void *p=fdt_getprop(orig,fdt_path_offset(orig,i?"/chosen":"/memory"),name,&a);
        const void *q=fdt_getprop(lk,fdt_path_offset(lk,i?"/chosen":"/memory"),name,&b);
        assert(p && q && a==b && !memcmp(p,q,a));
    }
    int dsi = fdt_path_offset(lk, "/soc/display-refresh@1400e000");
    const char *status = fdt_getprop(lk, dsi, "status", NULL);
    assert(status && !strcmp(status, "okay"));
    assert(fdt_node_offset_by_compatible(lk, -1, "simple-framebuffer") < 0);
    int mutex = fdt_node_offset_by_compatible(orig, -1, "mediatek,mt6885-disp-mutex");
    int mlen, dlen;
    const void *mreg = fdt_getprop(orig, mutex, "reg", &mlen);
    const fdt32_t *dreg = fdt_getprop(lk, dsi, "reg", &dlen);
    assert(mreg && dreg && mlen == 16 && dlen == 80 && !memcmp(mreg, dreg + 4, 16));
    assert(fdt32_to_cpu(dreg[17]) == 0x784fc000 && fdt32_to_cpu(dreg[19]) == 0x9f6000);
    int len;
    const unsigned char *fuses = fdt_getprop(orig, fdt_path_offset(orig, "/chosen"),
                                             "atag,devinfo", &len);
    assert(fuses && len >= 209 * 4);
    assert(!fdt_getprop(lk, fdt_path_offset(lk, "/chosen"), "atag,devinfo", NULL));
    for (int i = 0; i < 2; i++) {
        int tc = fdt_node_offset_by_compatible(lk, -1, i ? "mediatek,mt6893-lvts-ap" :
                                                           "mediatek,mt6893-lvts-mcu");
        const unsigned char *cal = fdt_getprop(lk, tc, "mediatek,lvts-calibration", &len);
        assert(cal && len == 88 && !memcmp(cal, fuses + 117 * 4, 16));
        assert(!memcmp(cal + 16, fuses + 191 * 4, 72));
    }
    /* An unknown panel must leave DSI alone. */
    memcpy(lk, orig, n);
    assert(!fdt_nop_property(lk, fdt_path_offset(lk, "/chosen"), "atag,videolfb"));
    assert(!fdt_nop_property(lk, fdt_path_offset(lk, "/chosen"), "atag,devinfo"));
    reno5pro_fixup_fdt(lk);
    int tc = fdt_node_offset_by_compatible(lk, -1, "mediatek,mt6893-lvts-ap");
    assert(!strcmp(fdt_getprop(lk, tc, "status", NULL), "disabled"));
    dsi = fdt_path_offset(lk, "/soc/display-refresh@1400e000");
    status = fdt_getprop(lk, dsi, "status", NULL);
    assert(status && !strcmp(status, "disabled"));
    printf("Matched %d hardware reservations, memory and initrd bounds.\n",count);
    assert(count > 0);
    return 0;
}
C
} >.work/check.c
cp "$build/arch/arm64/kernel/reno5pro-board.dtb" .work/
(cd .work; ld -r -b binary reno5pro-board.dtb -o data.o)
cc -o .work/check-handoff -Wl,-z,noexecstack -I"$lib" .work/check.c .work/data.o \
    "$build"/scripts/dtc/libfdt/*.o
.work/check-handoff <.work/device/live.dtb
