// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 dual RISC-V SCP handoff and legacy IPI transport on CPH2201. */
#include <linux/arm-smccc.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/sizes.h>
#include <linux/soc/mediatek/mtk_sip_svc.h>

#include "scp.h"

#define SCP_DVFS_CTRL		MTK_SIP_SMC_CMD(0x232)
#define SCP_SRAM_SIZE		0x180000
#define SCP_SHMEM_SIZE		(3 * SZ_1M)
#define SCP_BOOT_TIMEOUT_MS	3000
#define SCP_AWAKE_TIMEOUT_US	100000
#define SCP_CORE_RESET_RELEASE	0x00
#define SCP_CORE_RESET_HOLD	0x04
#define SCP_CORE_WATCHDOG	0x30
#define SCP_CORE_SHMEM_BASE	0x44
#define SCP_CORE_SHMEM_SIZE	0x48
#define SCP_CORE_STATUS		0x70
#define SCP_SPM_CLEAR		0x94
#define SCP_WAKE_SET		0xb14
#define SCP_WAKE_CLEAR		0xb18
#define SCP_WAKE_KEY		0xa0
#define SCP_WAKE_LOCK		BIT(0)
#define SCP_WAKE_UNLOCK		BIT(1)

/* Each of the 32 mailbox IRQ bits corresponds to an eight-byte slot. */
#define SCP_MBOX_SET		0x100
#define SCP_MBOX_CLEAR		0x10c
#define SCP_MBOX_SLOT(n)	((n) * 8)
#define SCP_MBOX1_READY		20
#define SCP_MBOX3_READY		15
#define SCP_MBOX_RX		17
#define SCP_MBOX_TX_BYTES	SCP_MBOX_SLOT(SCP_MBOX_RX)

struct mt6885_mailbox {
	struct mt6885_scp *scp;
	void __iomem *base;
	unsigned int number;
};

struct mt6885_scp {
	struct device *dev;
	struct mt6885_client *client;
	struct regmap *infra;
	void __iomem *cfg;
	void __iomem *core[2];
	struct mt6885_mailbox mbox[4];
	struct completion ready;
	bool failed;
};

/*
 * LK copies the loader into SRAM before booting the AP. Check that the
 * addresses it passes to the SCP refer to the separate, reserved firmware
 * image. Never supply an arbitrary AP address to the remote processor.
 */
static int mt6885_check_loader(struct device *dev, void __iomem *sram)
{
	struct device_node *reserved __free(device_node) = of_find_node_by_path("/reserved-memory");
	u32 loader = readl(sram + 4), loader_len = readl(sram + 8);
	u32 image = readl(sram + 12), image_len = readl(sram + 16);

	if (!reserved || !loader_len || !image_len || loader_len > SCP_SRAM_SIZE)
		goto invalid;

	for_each_child_of_node_scoped(reserved, np) {
		struct reserved_mem *rmem;
		phys_addr_t end;

		if (!strends(np->name, "-SCP-reserved") ||
		    !of_property_read_bool(np, "no-map"))
			continue;
		rmem = of_reserved_mem_lookup(np);
		if (!rmem)
			continue;
		end = rmem->base + rmem->size;
		if (loader >= rmem->base && (u64)loader + loader_len <= end &&
		    image >= rmem->base && (u64)image + image_len <= end)
			return 0;
	}
invalid:
	return dev_err_probe(dev, -EINVAL, "invalid LK SCP loader %#x/%#x image %#x/%#x\n",
			     loader, loader_len, image, image_len);
}

static irqreturn_t mt6885_mbox_irq(int irq, void *arg)
{
	struct mt6885_mailbox *mb = arg;
	struct mt6885_scp *scp = mb->scp;
	u32 pending = readl(mb->base + SCP_MBOX_CLEAR);
	struct mt6885_client *client = scp->client;
	struct {
		__le32 id;
		__le32 len;
		u8 data[NANOHUB_MAX_REPLY];
	} msg;
	bool received = false, ready = false;
	u32 len, slot;

	if (!pending)
		return IRQ_NONE;

	if (mb->number == 1 || mb->number == 3) {
		slot = mb->number == 1 ? SCP_MBOX1_READY : SCP_MBOX3_READY;
		if (pending & BIT(slot)) {
			u32 size = readl(mb->base + SCP_MBOX_SLOT(slot));

			if (size != SCP_SRAM_SIZE)
				WRITE_ONCE(scp->failed, true);
			ready = true;
		}
	} else if (pending & BIT(SCP_MBOX_RX)) {
		memcpy_fromio(&msg, mb->base + SCP_MBOX_TX_BYTES, sizeof(msg));
		received = true;
	}

	/* Acknowledge only the snapshot after copying the inbound message. */
	writel(1, scp->cfg + SCP_SPM_CLEAR);
	writel(pending, mb->base + SCP_MBOX_CLEAR);
	if (ready)
		complete(&scp->ready);
	if (received) {
		len = le32_to_cpu(msg.len);
		if (len <= sizeof(msg.data))
			client->receive(client, le32_to_cpu(msg.id), msg.data, len);
	}
	return IRQ_HANDLED;
}

static irqreturn_t mt6885_wdt_irq(int irq, void *arg)
{
	struct mt6885_scp *scp = arg;
	int i;

	WRITE_ONCE(scp->failed, true);
	for (i = 0; i < ARRAY_SIZE(scp->core); i++) {
		if (readl(scp->core[i] + SCP_CORE_WATCHDOG) & BIT(0))
			writel(1, scp->core[i] + SCP_CORE_WATCHDOG);
	}
	dev_err_ratelimited(scp->dev, "SCP watchdog, disabling sensor requests\n");
	complete(&scp->ready);
	return IRQ_HANDLED;
}

static int mt6885_wake(struct mt6885_scp *scp, u32 action)
{
	unsigned int val, request = SCP_WAKE_KEY | action;
	int ret, clear;

	ret = regmap_write(scp->infra, SCP_WAKE_SET, request);
	if (ret)
		return ret;
	ret = regmap_read_poll_timeout(scp->infra, SCP_WAKE_SET, val,
				       (val & request) == SCP_WAKE_KEY,
				       10, SCP_AWAKE_TIMEOUT_US);
	clear = regmap_write(scp->infra, SCP_WAKE_CLEAR, request);
	return ret ?: clear;
}

/* Calls are serialized by the NanoHub client across the entire exchange. */
int mt6885_scp_send(struct mt6885_client *client, u32 id, const void *data, u32 len)
{
	struct mt6885_scp *scp = client->scp;
	void __iomem *tx = scp->mbox[1].base;
	struct {
		__le32 id;
		__le32 len;
		u8 data[SCP_MBOX_TX_BYTES - 8];
	} msg = { .id = cpu_to_le32(id), .len = cpu_to_le32(len) };
	int ret, unlock;
	u32 val;

	if (READ_ONCE(scp->failed))
		return -EIO;
	if (len > sizeof(msg.data))
		return -EMSGSIZE;
	memcpy(msg.data, data, len);
	ret = mt6885_wake(scp, SCP_WAKE_LOCK);
	if (ret)
		return ret;
	ret = readl_poll_timeout(tx + SCP_MBOX_SET, val, !(val & BIT(0)), 10, 20000);
	if (!ret) {
		memcpy_toio(tx, &msg, sizeof(msg));
		writel(BIT(0), tx + SCP_MBOX_SET);
	}
	unlock = mt6885_wake(scp, SCP_WAKE_UNLOCK);
	return ret ?: unlock;
}

static int mt6885_register_irqs(struct platform_device *pdev, struct mt6885_scp *scp)
{
	static const char * const names[] = {
		"core0", "core1", "mbox1", "mbox2", "mbox3", "mbox4",
	};
	int i, irq, ret;

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		irq_handler_t handler = mt6885_wdt_irq;
		void *arg = scp;

		if (i >= ARRAY_SIZE(scp->core)) {
			struct mt6885_mailbox *mb = &scp->mbox[i - ARRAY_SIZE(scp->core)];

			mb->scp = scp;
			mb->number = i - ARRAY_SIZE(scp->core) + 1;
			mb->base = devm_platform_ioremap_resource_byname(pdev, names[i]);
			if (IS_ERR(mb->base))
				return PTR_ERR(mb->base);
			handler = mt6885_mbox_irq;
			arg = mb;
		}
		irq = platform_get_irq_byname(pdev, names[i]);
		if (irq < 0)
			return irq;
		ret = devm_request_irq(scp->dev, irq, handler, 0, names[i], arg);
		if (ret)
			return ret;
	}
	return 0;
}

static void mt6885_stop(void *arg)
{
	struct mt6885_scp *scp = arg;

	writel(1, scp->core[0] + SCP_CORE_RESET_HOLD);
	writel(1, scp->core[1] + SCP_CORE_RESET_HOLD);
	readl(scp->core[1] + SCP_CORE_RESET_HOLD);
}

static void mt6885_disable_vcore(void *arg)
{
	regulator_disable(arg);
}

static int mt6885_power_on(struct device *dev)
{
	struct regulator *vcore;
	struct clk *clk;
	int ret;

	clk = devm_clk_get_enabled(dev, NULL);
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	if (clk_get_rate(clk) != 26000000)
		return -EINVAL;

	/* MT6359P has a dedicated SSHUB vote, separate from VGPU11 itself. */
	vcore = devm_regulator_get_optional(dev, "vcore");
	if (IS_ERR(vcore))
		return PTR_ERR(vcore);
	ret = regulator_set_voltage(vcore, 550000, 550000);
	if (ret)
		return ret;
	ret = regulator_enable(vcore);
	if (ret)
		return ret;
	return devm_add_action_or_reset(dev, mt6885_disable_vcore, vcore);
}

static int mt6885_boot(struct mt6885_scp *scp, void __iomem *sram, struct resource *mem)
{
	struct device *dev = scp->dev;
	struct arm_smccc_res res;
	int ret;

	/* MT6885 passes the 26 MHz resource mask directly in x1. */
	arm_smccc_smc(SCP_DVFS_CTRL, BIT(0), 0, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		return dev_err_probe(dev, -EIO, "SCP 26 MHz vote failed (%ld)\n", res.a0);
	ret = mt6885_check_loader(dev, sram);
	if (ret)
		goto release;
	ret = devm_add_action_or_reset(dev, mt6885_stop, scp);
	if (ret)
		goto release;

	/* The first core brings up the second one from the same LK image. */
	writel(lower_32_bits(mem->start), scp->core[0] + SCP_CORE_SHMEM_BASE);
	writel(resource_size(mem), scp->core[0] + SCP_CORE_SHMEM_SIZE);
	writel(1, scp->core[0] + SCP_CORE_RESET_RELEASE);
	if (!wait_for_completion_timeout(&scp->ready, msecs_to_jiffies(SCP_BOOT_TIMEOUT_MS))) {
		dev_err(dev, "SCP ready timeout, core status %#x/%#x\n",
			readl(scp->core[0] + SCP_CORE_STATUS),
			readl(scp->core[1] + SCP_CORE_STATUS));
		ret = -ETIMEDOUT;
	} else if (READ_ONCE(scp->failed)) {
		ret = -EIO;
	} else {
		dev_info(dev, "LK SCP ready, shared memory %pr\n", mem);
	}
release:
	arm_smccc_smc(SCP_DVFS_CTRL, 0, 0, 0, 0, 0, 0, 0, &res);
	return ret ?: (res.a0 ? -EIO : 0);
}

int mt6885_scp_start(struct platform_device *pdev, struct mt6885_client *client)
{
	struct device *dev = &pdev->dev;
	struct mt6885_scp *scp;
	void __iomem *sram;
	struct resource mem;
	int ret;

	ret = of_reserved_mem_region_to_resource(dev->of_node, 0, &mem);
	if (ret)
		return ret;
	if (resource_size(&mem) != SCP_SHMEM_SIZE || !IS_ALIGNED(mem.start, SZ_16M) ||
	    mem.start < 0x50000000 || mem.end >= 0x90000000)
		return -ERANGE;
	scp = devm_kzalloc(dev, sizeof(*scp), GFP_KERNEL);
	if (!scp)
		return -ENOMEM;
	scp->dev = dev;
	scp->client = client;
	client->scp = scp;
	init_completion(&scp->ready);
	client->fifo_phys = mem.start + NANOHUB_FIFO_OFFSET;
	client->fifo = devm_ioremap_wc(dev, client->fifo_phys, NANOHUB_FIFO_SIZE);
	if (!client->fifo)
		return -ENOMEM;
	scp->infra = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,infracfg");
	if (IS_ERR(scp->infra))
		return PTR_ERR(scp->infra);
	sram = devm_platform_ioremap_resource_byname(pdev, "sram");
	if (IS_ERR(sram))
		return PTR_ERR(sram);
	scp->cfg = devm_platform_ioremap_resource_byname(pdev, "cfg");
	if (IS_ERR(scp->cfg))
		return PTR_ERR(scp->cfg);
	scp->core[0] = devm_platform_ioremap_resource_byname(pdev, "core0");
	if (IS_ERR(scp->core[0]))
		return PTR_ERR(scp->core[0]);
	scp->core[1] = devm_platform_ioremap_resource_byname(pdev, "core1");
	if (IS_ERR(scp->core[1]))
		return PTR_ERR(scp->core[1]);
	ret = mt6885_power_on(dev);
	if (ret)
		return dev_err_probe(dev, ret, "cannot power SCP\n");
	ret = mt6885_register_irqs(pdev, scp);
	if (ret)
		return ret;
	return mt6885_boot(scp, sram, &mem);
}
