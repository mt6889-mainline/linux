// SPDX-License-Identifier: GPL-2.0-only
/* Timed RAM-only check for a single local controller. No inquiry or pairing. */
#include <nolibc.h>
#include <poll.h>

/* The HCI socket ABI is in include/net/bluetooth/hci_sock.h, outside UAPI. */
#define AF_BLUETOOTH 31
#define SOCK_RAW 3
#define BTPROTO_HCI 1
#define SOL_HCI 0
#define HCI_FILTER 2
#define HCIDEVUP _IOW('H', 201, int)
#define HCIDEVDOWN _IOW('H', 202, int)
#define HCIGETDEVINFO _IOR('H', 211, int)
#define HCI_UP 1U
#define HCI_COMMAND_PKT 1
#define HCI_EVENT_PKT 4
#define EVT_COMMAND_COMPLETE 0x0e
#define READ_LOCAL_VERSION 0x1001
#define READ_BD_ADDR 0x1009
#define LE_READ_LOCAL_FEATURES 0x2003

struct hci_dev_info {
	uint16_t id;
	char name[8];
	uint8_t address[6];
	uint32_t flags;
	uint8_t type, features[8];
	uint32_t pkt_type, link_policy, link_mode;
	uint16_t acl_mtu, acl_pkts, sco_mtu, sco_pkts;
	uint32_t stats[10];
};

struct hci_filter {
	uint32_t types, events[2];
	uint16_t opcode;
};

_Static_assert(sizeof(struct hci_dev_info) == 92, "unexpected HCI device ABI");

static int read_local(int fd, uint16_t opcode, uint8_t *data, int len)
{
	struct hci_filter filter = {
		.types = 1U << HCI_EVENT_PKT,
		.events[0] = 1U << EVT_COMMAND_COMPLETE,
		.opcode = opcode,
	};
	uint8_t cmd[] = { HCI_COMMAND_PKT, opcode & 0xff, opcode >> 8, 0 };
	struct pollfd p = { .fd = fd, .events = POLLIN };
	uint8_t buf[260];
	int n;

	if (__sysret(__nolibc_syscall5(__NR_setsockopt, fd, SOL_HCI, HCI_FILTER,
				       &filter, sizeof(filter))) < 0)
		return -errno;
	n = write(fd, cmd, sizeof(cmd));
	if (n != sizeof(cmd))
		return n < 0 ? -errno : -EIO;
	n = poll(&p, 1, 2000);
	if (n <= 0)
		return n ? -errno : -ETIMEDOUT;
	n = read(fd, buf, sizeof(buf));
	if (n < 0)
		return -errno;
	if (n != len + 7 || buf[0] != HCI_EVENT_PKT || buf[1] != EVT_COMMAND_COMPLETE ||
	    buf[2] != len + 4 || buf[4] != cmd[1] || buf[5] != cmd[2] || buf[6])
		return -EPROTO;
	memcpy(data, buf + 7, len);
	return 0;
}

static int check_controller(int fd, char *msg, size_t size)
{
	const uint16_t addr[] = { AF_BLUETOOTH, 0, 0 };
	uint8_t ver[8], device[6], expected[6];
	struct hci_dev_info info = { 0 };
	int ret, file;

	if (ioctl(fd, HCIGETDEVINFO, &info) < 0)
		return -errno;
	if (!(info.flags & HCI_UP) || !info.acl_mtu || !info.acl_pkts)
		return -ENETDOWN;
	if (__sysret(__nolibc_syscall3(__NR_bind, fd, addr, sizeof(addr))) < 0)
		return -errno;
	ret = read_local(fd, READ_LOCAL_VERSION, ver, sizeof(ver));
	if (ret)
		return ret;
	ret = read_local(fd, READ_BD_ADDR, device, sizeof(device));
	if (ret)
		return ret;
	file = open("/lib/firmware/mediatek/mt6885/BT_Addr", O_RDONLY);
	if (file < 0)
		return -errno;
	ret = read(file, expected, sizeof(expected));
	close(file);
	if (ret != sizeof(expected) || memcmp(device, info.address, sizeof(device)))
		return -EIO;
	for (int i = 0; i < 6; i++)
		if (device[i] != expected[5 - i])
			return -EADDRNOTAVAIL;
	snprintf(msg, size,
		 "CPH2201 Bluetooth hci0 version %u manufacturer %u ACL MTU %u address verified\n",
		 ver[0], ver[4] | ver[5] << 8, info.acl_mtu);
	return 0;
}

static int check_le_after_idle(int fd)
{
	static const char success[] = "CPH2201 Bluetooth LE features verified after 200 ms pause\n";
	uint8_t features[8];
	int ret;

	/* Leave time for the 32 ms BTIF idle timer before the next command. */
	msleep(200);
	ret = read_local(fd, LE_READ_LOCAL_FEATURES, features, sizeof(features));
	if (ret)
		return ret;
	if (!memcmp(features, (uint8_t[8]){ 0 }, sizeof(features)))
		return -EOPNOTSUPP;
	write(1, success, sizeof(success) - 1);
	return 0;
}

int main(void)
{
	const char *stage = "socket";
	char msg[128];
	int fd, ret;

	fd = __sysret(__nolibc_syscall3(__NR_socket, AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI));
	if (fd < 0) {
		ret = -errno;
		goto report;
	}
	stage = "power up";
	for (int i = 0; ; i++) {
		if (!ioctl(fd, HCIDEVUP, 0) || errno == EALREADY)
			break;
		ret = -errno;
		if (ret != -ENODEV || i >= 30)
			goto out;
		msleep(100);
	}
	stage = "controller check";
	ret = check_controller(fd, msg, sizeof(msg));
	if (!ret) {
		stage = "LE features after idle";
		ret = check_le_after_idle(fd);
	}
	if (ioctl(fd, HCIDEVDOWN, 0) < 0 && !ret) {
		stage = "power down";
		ret = -errno;
	}
out:
	close(fd);
report:
	if (ret)
		snprintf(msg, sizeof(msg), "CPH2201 Bluetooth %s failed errno %d\n", stage, -ret);
	write(1, msg, strlen(msg));
	return !!ret;
}
