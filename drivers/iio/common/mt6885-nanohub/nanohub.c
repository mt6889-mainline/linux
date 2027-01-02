// SPDX-License-Identifier: GPL-2.0-only
/* Direct IIO reads through MT6885's legacy CHRE and sensor IPI protocols. */
#include <linux/completion.h>
#include <linux/crc32.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/iio/iio.h>
#include <linux/io.h>
#include <linux/mod_devicetable.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/unaligned.h>
#include <linux/wait.h>

#include "scp.h"

/* Android sensor types in CHRE commands, zero-based IDs in sensor IPIs. */
#define TYPE_ACCEL	1
#define TYPE_MAGN	2
#define TYPE_GYRO	4
#define TYPE_LIGHT	5
#define TYPE_RGBW	70

#define CHRE_SYNC	0x31
#define CHRE_ACK	0
#define CHRE_NACK	1
#define CHRE_BUSY	2
#define CHRE_WRITE	0x1091
#define CHRE_CONFIG	0x300
#define CHRE_HEADER	10
#define CHRE_CRC	4
#define CHRE_CMD_LEN	20
#define CHRE_RATE_HZ	(20 * 1024)
#define CHRE_RGBW_RATE	(10 * 1024)
#define CHRE_CFG_DATA	3
#define CHRE_CFG_SIZE	48
#define CALIBRATION_FILE "mediatek/cph2201-nanohub-cal.bin"

#define HUB_GET_DATA	2
#define HUB_SET_CONFIG	4
#define HUB_SET_CUST	5
#define HUB_SENSOR_INFO	12
#define HUB_NAME_LEN	16
#define HUB_NOTIFY	6
#define HUB_INIT_DONE	0
#define HUB_FIFO_FULL	1
#define HUB_DIRECT_PUSH	4
#define HUB_REQ_SIZE	48
#define HUB_TIMEOUT_MS	500
#define FIFO_HEADER	16
#define FIFO_EVENT_SIZE	44
#define FIFO_BYTES	rounddown(NANOHUB_FIFO_SIZE - FIFO_HEADER, FIFO_EVENT_SIZE)

struct mt6885_sample {
	u64 timestamp;
	unsigned long expires;
	s32 values[4];
};

struct mt6885_hub {
	struct mt6885_client client;
	struct device *dev;
	struct mutex lock;
	struct completion initialized;
	struct completion response;
	spinlock_t rx_lock;
	u32 expected_ipi;
	u32 seq;
	u8 reply[NANOHUB_MAX_REPLY];
	u32 reply_size;
	wait_queue_head_t events;
	u32 rp;
	u32 wp;
	struct mt6885_sample samples[TYPE_LIGHT + 1];
	char names[TYPE_LIGHT + 1][HUB_NAME_LEN + 1];
};

static void mt6885_receive(struct mt6885_client *client, u32 id, const u8 *data, u32 len)
{
	struct mt6885_hub *hub = container_of(client, struct mt6885_hub, client);

	if (id == IPI_SENSOR && len >= 4 && data[1] == HUB_NOTIFY) {
		switch (data[2]) {
		case HUB_INIT_DONE:
			complete(&hub->initialized);
			break;
		case HUB_FIFO_FULL:
		case HUB_DIRECT_PUSH:
			/* The notification union also holds two 64-bit timestamps. */
			if (len >= 12) {
				WRITE_ONCE(hub->wp, get_unaligned_le32(data + 8));
				wake_up(&hub->events);
			}
			break;
		}
		return;
	}

	guard(spinlock)(&hub->rx_lock);
	if (id && hub->expected_ipi == id && len <= sizeof(hub->reply)) {
		memcpy(hub->reply, data, len);
		hub->reply_size = len;
		hub->expected_ipi = 0;
		complete(&hub->response);
	}
}

static int mt6885_request(struct mt6885_hub *hub, u32 id, const void *data, u32 len,
			  u32 expected)
{
	int ret;

	scoped_guard(spinlock_irq, &hub->rx_lock) {
		reinit_completion(&hub->response);
		hub->expected_ipi = expected;
	}
	ret = mt6885_scp_send(&hub->client, id, data, len);
	if (!ret && expected &&
	    !wait_for_completion_timeout(&hub->response, msecs_to_jiffies(HUB_TIMEOUT_MS)))
		ret = -ETIMEDOUT;
	if (ret) {
		scoped_guard(spinlock_irq, &hub->rx_lock)
			hub->expected_ipi = 0;
		dev_err_ratelimited(hub->dev, "IPI %u response %u failed (%d)\n",
				    id, expected, ret);
	}
	return ret;
}

static int mt6885_sensor_cmd(struct mt6885_hub *hub, u8 sensor_id, u8 command)
{
	u8 req[HUB_REQ_SIZE] = { sensor_id, command };
	int ret;

	if (command == HUB_SET_CONFIG)
		put_unaligned_le32(hub->client.fifo_phys, req + 4);
	if (command == HUB_SET_CUST)
		put_unaligned_le32(HUB_SENSOR_INFO, req + 4);
	ret = mt6885_request(hub, IPI_SENSOR, req, sizeof(req), IPI_SENSOR);
	if (ret)
		return ret;
	if (hub->reply_size < 4 || hub->reply[0] != sensor_id || hub->reply[1] != command)
		return -EPROTO;
	return hub->reply[2] ? -EREMOTEIO : 0;
}

/* CHRE feeds a big-endian CRC engine one little-endian, zero-padded word at a time. */
static u32 mt6885_chre_crc(const u8 *data, size_t len)
{
	u32 crc = ~0U;

	while (len) {
		size_t n = min_t(size_t, 4, len);
		__le32 in = 0;
		__be32 word;

		memcpy(&in, data, n);
		word = cpu_to_be32(le32_to_cpu(in));
		crc = crc32_be(crc, (u8 *)&word, sizeof(word));
		len -= n;
		data += n;
	}
	return crc;
}

/* A positive result requests the second packet of a two-stage reply. */
static int mt6885_chre_check(struct mt6885_hub *hub, bool first)
{
	u8 *pkt = hub->reply;
	u32 size = hub->reply_size;
	u32 reason;

	if (size < CHRE_HEADER + CHRE_CRC || pkt[0] != CHRE_SYNC ||
	    size != CHRE_HEADER + pkt[9] + CHRE_CRC || get_unaligned_le32(pkt + 1) != hub->seq)
		return -EPROTO;
	if (get_unaligned_le32(pkt + size - CHRE_CRC) != mt6885_chre_crc(pkt, size - CHRE_CRC))
		return -EBADMSG;
	reason = get_unaligned_le32(pkt + 5);
	if (reason == CHRE_BUSY || reason == CHRE_NACK)
		return -EAGAIN;
	if (first && reason == CHRE_ACK)
		return 1;
	if (reason != CHRE_WRITE || pkt[9] != 1)
		return -EPROTO;
	return pkt[CHRE_HEADER] ? 0 : -EREMOTEIO;
}

static int mt6885_config(struct mt6885_hub *hub, u8 type, u8 action, u32 rate, const u8 *cfg)
{
	u8 packet[CHRE_HEADER + CHRE_CMD_LEN + CHRE_CFG_SIZE + CHRE_CRC] = { CHRE_SYNC };
	u32 size = CHRE_CMD_LEN + (cfg ? CHRE_CFG_SIZE : 0);
	u8 *cmd = packet + CHRE_HEADER;
	__le32 token;
	int ret, ack, attempt;

	put_unaligned_le32(++hub->seq, packet + 1);
	put_unaligned_le32(CHRE_WRITE, packet + 5);
	packet[9] = size;
	put_unaligned_le32(CHRE_CONFIG, cmd);
	/* Eight-byte latency stays zero to get unbatched samples. */
	put_unaligned_le32(rate, cmd + 12);
	cmd[16] = type;
	cmd[17] = action;
	if (cfg)
		memcpy(cmd + CHRE_CMD_LEN, cfg, CHRE_CFG_SIZE);
	put_unaligned_le32(mt6885_chre_crc(packet, CHRE_HEADER + size), cmd + size);

	/*
	 * CPH2201 completes a write directly. Other CHRE revisions first
	 * send an ACK. Return the received byte count for each packet.
	 */
	for (attempt = 0; attempt < 3; attempt++) {
		if (attempt)
			msleep(100);
		ret = mt6885_request(hub, IPI_CHRE, packet, CHRE_HEADER + size + CHRE_CRC,
				     IPI_CHRE);
		if (ret)
			return ret;
		ret = mt6885_chre_check(hub, true);
		token = cpu_to_le32(hub->reply_size);
		ack = mt6885_request(hub, IPI_CHREX, &token, sizeof(token),
				     ret > 0 ? IPI_CHRE : 0);
		if (ack)
			return ack;
		if (ret == -EAGAIN)
			continue;
		if (ret <= 0)
			return ret;
		ret = mt6885_chre_check(hub, false);
		token = cpu_to_le32(hub->reply_size);
		ack = mt6885_request(hub, IPI_CHREX, &token, sizeof(token), 0);
		if (ack || ret != -EAGAIN)
			return ack ?: ret;
	}
	return -EAGAIN;
}

static int mt6885_sensor_power(struct mt6885_hub *hub, u8 type, bool enable)
{
	/*
	 * TCS3701 uses LIGHT for identification and calibration. The
	 * measured brightness arrives on the separate RGBW stream.
	 */
	if (type == TYPE_LIGHT)
		return mt6885_config(hub, TYPE_RGBW, enable, CHRE_RGBW_RATE, NULL);
	return mt6885_config(hub, type, enable, CHRE_RATE_HZ, NULL);
}

/*
 * A per-device extract of the v2 oplus_custom Sensor block. Offsets within
 * that block are 40, 80 and 120 bytes. Preserve the original LE encoding.
 */
struct mt6885_calibration {
	__le32 als_gain;
	__le32 accel[3];
	__le32 gyro[3];
};

static void mt6885_apply_calibration(struct mt6885_hub *hub)
{
	const struct mt6885_calibration *cal;
	const struct firmware *fw;
	u8 cfg[CHRE_CFG_SIZE] = {};
	int ret;

	ret = request_firmware_direct(&fw, CALIBRATION_FILE, hub->dev);
	if (ret)
		return;
	if (fw->size != sizeof(*cal)) {
		dev_warn(hub->dev, "incorrect sensor calibration length %zu\n", fw->size);
		goto out;
	}
	cal = (const struct mt6885_calibration *)fw->data;
	/* Inertial words 0..2 are dynamic biases, 3..5 are factory offsets. */
	memcpy(cfg + 12, cal->accel, sizeof(cal->accel));
	ret = mt6885_config(hub, TYPE_ACCEL, CHRE_CFG_DATA, 0, cfg);
	if (ret)
		goto out;
	memcpy(cfg + 12, cal->gyro, sizeof(cal->gyro));
	ret = mt6885_config(hub, TYPE_GYRO, CHRE_CFG_DATA, 0, cfg);
	if (ret)
		goto out;
	memset(cfg, 0, sizeof(cfg));
	memcpy(cfg, &cal->als_gain, sizeof(cal->als_gain));
	ret = mt6885_config(hub, TYPE_LIGHT, CHRE_CFG_DATA, 0, cfg);
	if (!ret)
		dev_info(hub->dev, "factory calibration sent for acceleration, gyro and light\n");
out:
	if (ret)
		dev_warn(hub->dev, "factory calibration failed (%d)\n", ret);
	release_firmware(fw);
}

static bool mt6885_decode(struct mt6885_sample *sample, const u8 *event)
{
	u64 timestamp = get_unaligned_le64(event + 4);
	int i;

	/* Ignore flush, bias and calibration reports as well as stale data. */
	if (event[1] || timestamp <= sample->timestamp)
		return false;
	for (i = 0; i < ARRAY_SIZE(sample->values); i++)
		sample->values[i] = get_unaligned_le32(event + 12 + i * 4);
	sample->timestamp = timestamp;
	return true;
}

static int mt6885_sample_fifo(struct mt6885_hub *hub, u8 type)
{
	unsigned long timeout = msecs_to_jiffies(HUB_TIMEOUT_MS);
	void __iomem *fifo = hub->client.fifo;
	u8 event[FIFO_EVENT_SIZE];
	u8 stream = type == TYPE_LIGHT ? TYPE_RGBW : type;
	bool found = false;
	u32 wp;

	do {
		timeout = wait_event_timeout(hub->events, READ_ONCE(hub->wp) != hub->rp,
					     timeout);
		if (!timeout)
			return -ETIMEDOUT;
		wp = READ_ONCE(hub->wp);
		if (wp > FIFO_BYTES || wp % FIFO_EVENT_SIZE)
			return -EPROTO;
		/* Consume only up to the pointer delivered by this notification. */
		dma_rmb();
		while (hub->rp != wp) {
			if (hub->rp == FIFO_BYTES) {
				hub->rp = 0;
				continue;
			}
			memcpy_fromio(event, fifo + FIFO_HEADER + hub->rp, sizeof(event));
			hub->rp += sizeof(event);
			if (event[0] == stream - 1 && mt6885_decode(&hub->samples[type], event))
				found = true;
		}
		writel(wp, fifo);
	} while (!found);
	return 0;
}

static int mt6885_sample_once(struct mt6885_hub *hub, u8 type)
{
	struct mt6885_sample *sample = &hub->samples[type];
	u32 wp = READ_ONCE(hub->wp);
	int ret, off;

	/* Drop reports queued while the preceding disable was in flight. */
	if (wp > FIFO_BYTES || wp % FIFO_EVENT_SIZE)
		return -EPROTO;
	if (hub->rp != wp) {
		hub->rp = wp;
		writel(wp, hub->client.fifo);
	}

	ret = mt6885_sensor_power(hub, type, true);
	if (ret) {
		dev_err_ratelimited(hub->dev, "sensor %u enable failed (%d)\n", type, ret);
		goto disable;
	}
	ret = mt6885_sample_fifo(hub, type);
	if (ret == -ETIMEDOUT && type != TYPE_LIGHT) {
		/* Query the sensor cache if a motion report missed the FIFO. */
		ret = mt6885_sensor_cmd(hub, type - 1, HUB_GET_DATA);
		if (!ret && (hub->reply_size != HUB_REQ_SIZE ||
			     !mt6885_decode(sample, hub->reply + 4)))
			ret = -ENODATA;
	}
disable:
	off = mt6885_sensor_power(hub, type, false);
	if (off)
		dev_err_ratelimited(hub->dev, "sensor %u disable failed (%d)\n", type, off);
	if (ret || off)
		return ret ?: off;
	/* Adjacent X/Y/Z sysfs reads should refer to the same conversion. */
	sample->expires = jiffies + msecs_to_jiffies(100);
	return 0;
}

static int mt6885_read_raw(struct iio_dev *indio_dev, const struct iio_chan_spec *chan,
			   int *val, int *val2, long mask)
{
	struct mt6885_hub *hub = iio_priv(indio_dev);
	struct mt6885_sample *sample = &hub->samples[chan->address];
	int ret;

	if (mask == IIO_CHAN_INFO_SCALE) {
		*val = 0;
		switch (chan->type) {
		case IIO_ACCEL:
			*val2 = 1000;	/* mm/s^2 to m/s^2 */
			break;
		case IIO_ANGL_VEL:
			*val2 = 1;	/* microradians/s to radians/s */
			break;
		case IIO_MAGN:
			*val2 = 100;	/* 0.01 microtesla to gauss */
			break;
		default:
			return -EINVAL;
		}
		return IIO_VAL_INT_PLUS_MICRO;
	}
	if (mask != IIO_CHAN_INFO_RAW)
		return -EINVAL;

	guard(mutex)(&hub->lock);
	if (!sample->timestamp || time_after_eq(jiffies, sample->expires)) {
		ret = mt6885_sample_once(hub, chan->address);
		if (ret)
			return ret;
	}
	if (chan->type == IIO_INTENSITY)
		*val = sample->values[chan->channel];
	else
		*val = sample->values[chan->modified ? chan->channel2 - IIO_MOD_X : 0];
	return IIO_VAL_INT;
}

#define HUB_AXIS(_type, _mod, _id) { \
	.type = _type, .modified = 1, .channel2 = IIO_MOD_##_mod, .address = _id, \
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW), \
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE), \
}

#define HUB_RGBW(_index) { \
	.type = IIO_INTENSITY, .indexed = 1, .channel = _index, \
	.address = TYPE_LIGHT, \
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW), \
}

static const struct iio_chan_spec mt6885_channels[] = {
	HUB_AXIS(IIO_ACCEL, X, TYPE_ACCEL),
	HUB_AXIS(IIO_ACCEL, Y, TYPE_ACCEL),
	HUB_AXIS(IIO_ACCEL, Z, TYPE_ACCEL),
	HUB_AXIS(IIO_ANGL_VEL, X, TYPE_GYRO),
	HUB_AXIS(IIO_ANGL_VEL, Y, TYPE_GYRO),
	HUB_AXIS(IIO_ANGL_VEL, Z, TYPE_GYRO),
	HUB_AXIS(IIO_MAGN, X, TYPE_MAGN),
	HUB_AXIS(IIO_MAGN, Y, TYPE_MAGN),
	HUB_AXIS(IIO_MAGN, Z, TYPE_MAGN),
	HUB_RGBW(0),
	HUB_RGBW(1),
	HUB_RGBW(2),
	HUB_RGBW(3),
	{
		.type = IIO_LIGHT,
		.address = TYPE_LIGHT,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	},
};

static int mt6885_read_label(struct iio_dev *indio_dev, const struct iio_chan_spec *chan,
			     char *label)
{
	struct mt6885_hub *hub = iio_priv(indio_dev);
	const char *name = hub->names[chan->address];

	if (!*name)
		return -ENODATA;
	if (chan->type == IIO_INTENSITY)
		return sysfs_emit(label, "%s-rgbw-%u\n", name, chan->channel);
	return sysfs_emit(label, "%s\n", name);
}

static const struct iio_info mt6885_info = {
	.read_raw = mt6885_read_raw,
	.read_label = mt6885_read_label,
};

static int mt6885_nanohub_probe(struct platform_device *pdev)
{
	static const u8 sensors[] = { TYPE_ACCEL, TYPE_GYRO, TYPE_MAGN, TYPE_LIGHT };
	struct device *dev = &pdev->dev;
	struct mt6885_hub *hub;
	struct iio_dev *indio_dev;
	__le32 start = 0;
	int i, ret;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*hub));
	if (!indio_dev)
		return -ENOMEM;
	hub = iio_priv(indio_dev);
	hub->dev = dev;
	hub->client.receive = mt6885_receive;
	mutex_init(&hub->lock);
	spin_lock_init(&hub->rx_lock);
	init_completion(&hub->initialized);
	init_completion(&hub->response);
	init_waitqueue_head(&hub->events);

	ret = mt6885_scp_start(pdev, &hub->client);
	if (ret)
		return dev_err_probe(dev, ret, "SCP startup failed\n");
	ret = mt6885_scp_send(&hub->client, IPI_SENSOR_INIT_START, &start, sizeof(start));
	if (ret)
		return dev_err_probe(dev, ret, "NanoHub start request failed\n");
	if (!wait_for_completion_timeout(&hub->initialized, msecs_to_jiffies(3000)))
		return dev_err_probe(dev, -ETIMEDOUT, "NanoHub did not report init done\n");

	memset_io(hub->client.fifo, 0, FIFO_HEADER);
	writel(FIFO_BYTES, hub->client.fifo + 8);
	ret = mt6885_sensor_cmd(hub, 0, HUB_SET_CONFIG);
	if (ret)
		return dev_err_probe(dev, ret, "NanoHub FIFO setup failed\n");

	for (i = 0; i < ARRAY_SIZE(sensors); i++) {
		u8 type = sensors[i];

		ret = mt6885_sensor_cmd(hub, type - 1, HUB_SET_CUST);
		if (ret || hub->reply_size < 8 + HUB_NAME_LEN ||
		    get_unaligned_le32(hub->reply + 4) != HUB_SENSOR_INFO)
			continue;
		/* The name field may use all 16 bytes without a terminator. */
		memcpy(hub->names[type], hub->reply + 8, HUB_NAME_LEN);
		dev_info(dev, "sensor %u %s\n", type, hub->names[type]);
	}

	mt6885_apply_calibration(hub);
	indio_dev->name = "mt6885-nanohub";
	indio_dev->info = &mt6885_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = mt6885_channels;
	indio_dev->num_channels = ARRAY_SIZE(mt6885_channels);
	ret = devm_iio_device_register(dev, indio_dev);
	if (!ret)
		dev_info(dev, "NanoHub initialized, sensor FIFO configured\n");
	return ret;
}

static const struct of_device_id mt6885_nanohub_match[] = {
	{ .compatible = "oppo,cph2201-nanohub" },
	{ }
};

static struct platform_driver mt6885_nanohub_driver = {
	.probe = mt6885_nanohub_probe,
	.driver = {
		.name = "mt6885-nanohub",
		.of_match_table = mt6885_nanohub_match,
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(mt6885_nanohub_driver);
