#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$ROOT"
lib=linux-7.4/scripts/dtc/libfdt
src=linux-7.4/arch/arm64/kernel/reno5pro.c
build=$RENO_BUILD
cmp "$build/arch/arm64/boot/dts/mediatek/$RENO_DTB.dtb" \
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
static void compare_property(const void *stock, int source, const void *board,
                             int target, const char *key, int len)
{
    int a, b;
    const void *left = fdt_getprop(stock, source, key, &a);
    const void *right = fdt_getprop(board, target, key, &b);

    assert(left && right && a == len && b == len && !memcmp(left, right, len));
}

static int provider(const void *fdt, int node, const char *key)
{
    int len;
    const fdt32_t *id = fdt_getprop(fdt, node, key, &len);

    assert(id && len == sizeof(*id));
    int supplier = fdt_node_offset_by_phandle(fdt, fdt32_to_cpu(*id));
    assert(supplier >= 0);
    return supplier;
}

static void check_radios(const void *stock, const void *board)
{
    static const struct {
        const char *name;
        int regs, irqs, pool;
    } devices[] = {
        { "/btif@1100c000", 3, 3, 0 },
        { "/consys@18000000", 16, 0, 1 },
        { "/bt@18000000", 7, 2, 0 },
        { "/wifi@18000000", 1, 2, 1 },
    };
    for (size_t i = 0; i < ARRAY_SIZE(devices); i++) {
        char path[40];
        snprintf(path, sizeof(path), "/soc%s", devices[i].name);
        int a = fdt_path_offset(stock, devices[i].name);
        int b = fdt_path_offset(board, path);
        compare_property(stock, a, board, b, "reg", devices[i].regs * 16);
        if (devices[i].irqs)
            compare_property(stock, a, board, b, "interrupts", devices[i].irqs * 12);
        if (!devices[i].pool)
            continue;
        a = provider(stock, a, "memory-region");
        b = provider(board, b, "memory-region");
        compare_property(stock, a, board, b, "size", 8);
        compare_property(stock, a, board, b, "alignment", 8);
        compare_property(stock, a, board, b, "alloc-ranges", 16);
        assert(!strcmp(fdt_get_name(stock, a, NULL), fdt_get_name(board, b, NULL)));
        assert(fdt_getprop(board, b, "no-map", NULL));
    }
    puts("Verified CPH2201 radio registers, IRQs and DMA reservations against OPPO.");
}

static void check_video_smi(const void *stock, const void *board)
{
    unsigned int seen = 0;
    int node = -1;

    while ((node = fdt_node_offset_by_compatible(board, node, "mediatek,mt6893-smi-larb")) >= 0) {
        int len;
        const fdt32_t *id = fdt_getprop(board, node, "mediatek,larb-id", &len);
        assert(id && len == sizeof(*id));
        unsigned int n = fdt32_to_cpu(*id);
        if (n < 2) continue;
        assert(n == 4 || n == 5 || n == 7 || n == 8);
        assert(!(seen & (1U << n)));
        seen |= 1U << n;
        char name[40];
        snprintf(name, sizeof(name), "mediatek,smi_larb%u", n);
        int source = fdt_node_offset_by_compatible(stock, -1, name);
        compare_property(stock, source, board, node, "reg", 16);
        compare_property(stock, source, board, node, "interrupts", 12);
        compare_property(stock, source, board, node, "mediatek,larb-id", 4);
        int common = provider(board, node, "mediatek,smi");
        /* OPPO smi_port.h maps LARB4 and LARB8 to MDP common ports 2 and 3. */
        int orig = fdt_path_offset(stock, n == 4 || n == 8 ?
                                   "/mdp_smi_common@1f002000" : "/smi_common@1411f000");
        compare_property(stock, orig, board, common, "reg", 16);
        const fdt32_t *port = fdt_getprop(board, node, "mediatek,comm-port-id", &len);
        assert(port && len == sizeof(*port) && fdt32_to_cpu(*port) == (n < 7 ? 2 : 3));
    }
    assert(seen == ((1U << 4) | (1U << 5) | (1U << 7) | (1U << 8)));
    puts("Verified four codec LARBs and both SMI common routes against OPPO.");
}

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
    int v2 = fdt_path_offset(lk, "/display-subsystem") >= 0;
    const char *path = v2 ? "/display-subsystem" : "/soc/display-refresh@1400e000";
    int dsi = fdt_path_offset(lk, path);
    const char *status = fdt_getprop(lk, dsi, "status", NULL);
    assert(status && !strcmp(status, "okay"));
    assert(fdt_node_offset_by_compatible(lk, -1, "simple-framebuffer") < 0);
    if (fdt_path_offset(lk, "/soc/consys@18000000") >= 0)
        check_radios(orig, lk);
    if (v2) {
        check_video_smi(orig, lk);
        assert(fdt_path_offset(lk, "/soc/display-refresh@1400e000") < 0);
        assert(fdt_node_offset_by_compatible(lk, -1, "oppo,cph2201-ana6705") >= 0);
        int cnt = 0, comp;
        fdt_for_each_subnode(comp, lk, dsi) {
            int bytes;
            const char *name = fdt_getprop(lk, comp, "compatible", NULL);
            const void *reg = fdt_getprop(lk, comp, "reg", &bytes);
            int source = -1;
            assert(name && reg && bytes == 16);
            while ((source = fdt_node_offset_by_compatible(orig, source, name)) >= 0) {
                const void *raw = fdt_getprop(orig, source, "reg", &bytes);
                if (!raw || bytes != 16 || memcmp(raw, reg, 16)) continue;
                const void *irq = fdt_getprop(lk, comp, "interrupts", &bytes);
                if (irq) {
                    assert(bytes == 12);
                    raw = fdt_getprop(orig, source, "interrupts", &bytes);
                    assert(raw && bytes == 12 && !memcmp(raw, irq, 12));
                }
                break;
            }
            assert(source >= 0);
            cnt++;
        }
        printf("Verified %d downstream display register ranges against LK.\n", cnt);
        assert(cnt == 30);
        assert(fdt_getprop(lk, fdt_path_offset(lk, "/chosen"), "atag,videolfb", NULL));
    } else {
        int mutex = fdt_node_offset_by_compatible(orig, -1, "mediatek,mt6885-disp-mutex");
        int mlen, dlen;
        const void *mreg = fdt_getprop(orig, mutex, "reg", &mlen);
        const fdt32_t *dreg = fdt_getprop(lk, dsi, "reg", &dlen);
        assert(mreg && dreg && mlen == 16 && dlen == 80 && !memcmp(mreg, dreg + 4, 16));
        assert(fdt32_to_cpu(dreg[17]) == 0x784fc000 && fdt32_to_cpu(dreg[19]) == 0x9f6000);
    }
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
    int dvfsrc = fdt_path_offset(lk, "/soc/system-controller@10012000");
    int dramc = fdt_node_offset_by_compatible(orig, -1, "mediatek,mt6885-dramc");
    assert(dvfsrc >= 0 && dramc >= 0);
    const fdt32_t *bin = fdt_getprop(lk, dvfsrc, "mediatek,vcore-bin", &len);
    assert(bin && len == 4 && fdt32_to_cpu(*bin) == (get_unaligned_le32(fuses + 135 * 4) & 7));
    const void *rates = fdt_getprop(orig, dramc, "freq_step", &len);
    assert(rates && len == 28);
    const void *trained = fdt_getprop(lk, dvfsrc, "mediatek,dram-rates", &len);
    assert(trained && len == 28 && !memcmp(trained, rates, len));
    puts("Verified the VCORE bin and seven DRAM rates against LK.");
    memcpy(lk, orig, n);
    assert(!fdt_nop_property(lk, dramc, "freq_step"));
    reno5pro_fixup_fdt(lk);
    dvfsrc = fdt_path_offset(lk, "/soc/system-controller@10012000");
    assert(dvfsrc >= 0 && !fdt_getprop(lk, dvfsrc, "mediatek,dram-rates", NULL));
    assert(!fdt_getprop(lk, dvfsrc, "mediatek,vcore-bin", NULL));
    /* An unknown panel must leave DSI alone. */
    memcpy(lk, orig, n);
    assert(!fdt_nop_property(lk, fdt_path_offset(lk, "/chosen"), "atag,videolfb"));
    assert(!fdt_nop_property(lk, fdt_path_offset(lk, "/chosen"), "atag,devinfo"));
    reno5pro_fixup_fdt(lk);
    dvfsrc = fdt_path_offset(lk, "/soc/system-controller@10012000");
    assert(dvfsrc >= 0 && !fdt_getprop(lk, dvfsrc, "mediatek,dram-rates", NULL));
    assert(!fdt_getprop(lk, dvfsrc, "mediatek,vcore-bin", NULL));
    int tc = fdt_node_offset_by_compatible(lk, -1, "mediatek,mt6893-lvts-ap");
    assert(!strcmp(fdt_getprop(lk, tc, "status", NULL), "disabled"));
    dsi = fdt_path_offset(lk, path);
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
