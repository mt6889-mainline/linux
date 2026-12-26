// SPDX-License-Identifier: GPL-2.0-only
/* Test the local station interface without scanning or associating. */
#include <nolibc.h>
#include <linux/genetlink.h>
#include <linux/nl80211.h>
#include <linux/sockios.h>
#include <poll.h>

#define AF_NETLINK 16
#define SOCK_RAW 3
#define IFF_UP 1

/* wlan_drv_gen4m/os/linux/include/gl_vendor.h and include/wlan_lib.h */
#define GOOGLE_OUI 0x001a11
#define WIFI_SUBCMD_GET_FEATURE_SET 2

/* linux/if.h requires sys/socket.h, which nolibc does not supply. */
struct ifreq {
	char name[16];
	union {
		short flags;
		int index;
		uint64_t padding[3];
	};
};
_Static_assert(sizeof(struct ifreq) == 40, "unexpected arm64 ifreq ABI");

struct message {
	struct nlmsghdr nl;
	struct genlmsghdr genl;
	uint8_t attrs[8192];
};

static void put_attr(struct message *msg, uint16_t type, const void *data, int len)
{
	struct nlattr *a = (void *)((uint8_t *)msg + msg->nl.nlmsg_len);

	a->nla_type = type;
	a->nla_len = NLA_HDRLEN + len;
	memcpy(a + 1, data, len);
	msg->nl.nlmsg_len += NLA_ALIGN(a->nla_len);
}

static int get_attr(const struct message *msg, uint16_t type, void *data, int len)
{
	const uint8_t *p = msg->attrs;
	int left = msg->nl.nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;

	while (left >= NLA_HDRLEN) {
		const struct nlattr *a = (const void *)p;

		if (a->nla_len < NLA_HDRLEN || NLA_ALIGN(a->nla_len) > left)
			return -EPROTO;
		if ((a->nla_type & NLA_TYPE_MASK) == type) {
			if (a->nla_len != NLA_HDRLEN + len)
				return -EPROTO;
			memcpy(data, a + 1, len);
			return 0;
		}
		p += NLA_ALIGN(a->nla_len);
		left -= NLA_ALIGN(a->nla_len);
	}
	return -ENODATA;
}

static int query(int fd, struct message *msg, uint16_t family, uint8_t cmd, int index)
{
	static uint32_t seq;
	const struct sockaddr_nl kernel = { .nl_family = AF_NETLINK };
	const uint32_t oui = GOOGLE_OUI, subcmd = WIFI_SUBCMD_GET_FEATURE_SET;
	struct pollfd p = { .fd = fd, .events = POLLIN };
	uint8_t reply;
	int n;

	memset(msg, 0, sizeof(*msg));
	msg->nl.nlmsg_type = family;
	msg->nl.nlmsg_flags = NLM_F_REQUEST;
	msg->nl.nlmsg_seq = ++seq;
	msg->nl.nlmsg_len = NLMSG_HDRLEN + GENL_HDRLEN;
	msg->genl.cmd = cmd;
	msg->genl.version = 1;
	if (family == GENL_ID_CTRL) {
		put_attr(msg, CTRL_ATTR_FAMILY_NAME, NL80211_GENL_NAME, sizeof(NL80211_GENL_NAME));
		reply = CTRL_CMD_NEWFAMILY;
	} else {
		put_attr(msg, NL80211_ATTR_IFINDEX, &index, sizeof(index));
		reply = NL80211_CMD_NEW_INTERFACE;
		if (cmd == NL80211_CMD_VENDOR) {
			put_attr(msg, NL80211_ATTR_VENDOR_ID, &oui, sizeof(oui));
			put_attr(msg, NL80211_ATTR_VENDOR_SUBCMD, &subcmd, sizeof(subcmd));
			reply = NL80211_CMD_VENDOR;
		}
	}
	n = __sysret(__nolibc_syscall6(__NR_sendto, fd, msg, msg->nl.nlmsg_len, 0,
				       &kernel, sizeof(kernel)));
	if (n < 0)
		return -errno;
	n = poll(&p, 1, 2000);
	if (n <= 0)
		return n ? -errno : -ETIMEDOUT;
	n = read(fd, msg, sizeof(*msg));
	if (n < 0)
		return -errno;
	if (!NLMSG_OK(&msg->nl, n) || msg->nl.nlmsg_seq != seq)
		return -EPROTO;
	if (msg->nl.nlmsg_type == NLMSG_ERROR) {
		const struct nlmsgerr *err = NLMSG_DATA(&msg->nl);

		if (msg->nl.nlmsg_len < NLMSG_LENGTH(sizeof(*err)) || !err->error)
			return -EPROTO;
		return err->error;
	}
	if (msg->nl.nlmsg_len < NLMSG_LENGTH(GENL_HDRLEN) ||
	    msg->nl.nlmsg_type != family || msg->genl.cmd != reply)
		return -EPROTO;
	return 0;
}

static int check_station(int fd, int index, const char **stage)
{
	struct message msg;
	uint32_t ifindex, type, phy, vendor_phy;
	uint64_t features;
	uint16_t family;
	int ret;

	*stage = "nl80211 lookup";
	ret = query(fd, &msg, GENL_ID_CTRL, CTRL_CMD_GETFAMILY, 0);
	if (ret)
		return ret;
	ret = get_attr(&msg, CTRL_ATTR_FAMILY_ID, &family, sizeof(family));
	if (ret)
		return ret;
	*stage = "GET_INTERFACE";
	ret = query(fd, &msg, family, NL80211_CMD_GET_INTERFACE, index);
	if (ret)
		return ret;
	if (get_attr(&msg, NL80211_ATTR_IFINDEX, &ifindex, sizeof(ifindex)) ||
	    get_attr(&msg, NL80211_ATTR_IFTYPE, &type, sizeof(type)) ||
	    get_attr(&msg, NL80211_ATTR_WIPHY, &phy, sizeof(phy)) ||
	    ifindex != index || type != NL80211_IFTYPE_STATION)
		return -EPROTO;

	/* Gen4m registers wlan0 before u4ReadyFlag is set. This read-only
	 * query returns EFAULT until the adapter initialization finishes.
	 */
	*stage = "driver readiness";
	for (int i = 0; ; i++) {
		ret = query(fd, &msg, family, NL80211_CMD_VENDOR, index);
		if (ret != -EFAULT || i >= 20)
			break;
		msleep(100);
	}
	if (ret)
		return ret;
	if (get_attr(&msg, NL80211_ATTR_WIPHY, &vendor_phy, sizeof(vendor_phy)) ||
	    get_attr(&msg, NL80211_ATTR_VENDOR_DATA, &features, sizeof(features)) ||
	    vendor_phy != phy || !features)
		return -EPROTO;
	return 0;
}

int main(void)
{
	struct ifreq req = { .name = "wlan0" };
	const char *stage = "socket";
	int fd, index, ret;
	short flags;
	char msg[128];

	fd = __sysret(__nolibc_syscall3(__NR_socket, AF_NETLINK, SOCK_RAW, NETLINK_GENERIC));
	if (fd < 0) {
		ret = -errno;
		goto report;
	}
	stage = "wlan0 lookup";
	for (int i = 0; ioctl(fd, SIOCGIFINDEX, &req) < 0; i++) {
		ret = -errno;
		if (ret != -ENODEV || i >= 50)
			goto out;
		msleep(100);
	}
	index = req.index;
	stage = "read flags";
	if (ioctl(fd, SIOCGIFFLAGS, &req) < 0) {
		ret = -errno;
		goto out;
	}
	flags = req.flags;
	stage = "interface up";
	if (!(flags & IFF_UP)) {
		req.flags |= IFF_UP;
		if (ioctl(fd, SIOCSIFFLAGS, &req) < 0) {
			ret = -errno;
			goto out;
		}
	}
	if (ioctl(fd, SIOCGIFFLAGS, &req) < 0)
		ret = -errno;
	else if (!(req.flags & IFF_UP))
		ret = -ENETDOWN;
	else
		ret = check_station(fd, index, &stage);
	if (!(flags & IFF_UP)) {
		req.flags = flags;
		if (ioctl(fd, SIOCSIFFLAGS, &req) < 0 && !ret) {
			stage = "restore flags";
			ret = -errno;
		}
	}
out:
	close(fd);
report:
	if (ret)
		snprintf(msg, sizeof(msg), "CPH2201 Wi-Fi %s failed errno %d\n", stage, -ret);
	else
		snprintf(msg, sizeof(msg), "CPH2201 Wi-Fi wlan0 up nl80211 station driver ready\n");
	write(1, msg, strlen(msg));
	return !!ret;
}
