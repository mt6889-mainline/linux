/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MT6885_NANOHUB_SCP_H
#define _MT6885_NANOHUB_SCP_H

#include <linux/types.h>

struct platform_device;
struct mt6885_scp;

/* The first 320256 bytes of the 3 MiB shared pool are reserved for VOW. */
#define NANOHUB_FIFO_OFFSET	0x4e300
#define NANOHUB_FIFO_SIZE	0x100000
#define NANOHUB_MAX_REPLY	112

/* Legacy IPI IDs multiplexed through the SCP message pool. */
enum mt6885_ipi {
	IPI_CHRE = 1,
	IPI_CHREX,
	IPI_SENSOR,
	IPI_SENSOR_INIT_START,
};

struct mt6885_client {
	void (*receive)(struct mt6885_client *client, u32 id, const u8 *data, u32 len);
	struct mt6885_scp *scp;
	void __iomem *fifo;
	u32 fifo_phys;
};

int mt6885_scp_start(struct platform_device *pdev, struct mt6885_client *client);
int mt6885_scp_send(struct mt6885_client *client, u32 id, const void *data, u32 len);

#endif
