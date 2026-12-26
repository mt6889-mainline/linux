// SPDX-License-Identifier: GPL-2.0-only
/* Check station readiness and passive reception without associating. */
#include <nolibc.h>
#include <linux/genetlink.h>
#include <linux/nl80211.h>
#include <linux/sockios.h>
#include <poll.h>

#define AF_NETLINK 16
#define SOCK_RAW 3
#define IFF_UP 1
#define SOL_NETLINK 270
#define MSG_TRUNC 0x20
#define MSG_DONTWAIT 0x40
#define TEST_TIMEOUT_MS 11000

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
	uint8_t attrs[32768 - NLMSG_HDRLEN - GENL_HDRLEN];
};

struct station {
	int fd, index;
	uint16_t family;
	uint32_t seq, ps;
	long deadline;
	struct message msg;
};

struct attrs {
	const void *data;
	int len;
};

static void put_attr(struct message *msg, uint16_t type, const void *data, int len)
{
	struct nlattr *a = (void *)((uint8_t *)msg + msg->nl.nlmsg_len);

	a->nla_type = type;
	a->nla_len = NLA_HDRLEN + len;
	memcpy(a + 1, data, len);
	msg->nl.nlmsg_len += NLA_ALIGN(a->nla_len);
}

static struct attrs msg_attrs(const struct nlmsghdr *nl)
{
	return (struct attrs) {
		.data = (const uint8_t *)NLMSG_DATA(nl) + GENL_HDRLEN,
		.len = nl->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN,
	};
}

static int next_attr(struct attrs *list, struct attrs *value)
{
	const struct nlattr *a = list->data;

	if (!list->len)
		return -ENODATA;
	if (list->len < NLA_HDRLEN || a->nla_len < NLA_HDRLEN ||
	    NLA_ALIGN(a->nla_len) > list->len)
		return -EPROTO;
	value->data = a + 1;
	value->len = a->nla_len - NLA_HDRLEN;
	list->data = (const uint8_t *)a + NLA_ALIGN(a->nla_len);
	list->len -= NLA_ALIGN(a->nla_len);
	return a->nla_type & NLA_TYPE_MASK;
}

static int find_attr(struct attrs list, uint16_t type, struct attrs *value)
{
	int id;

	while ((id = next_attr(&list, value)) >= 0)
		if (id == type)
			return 0;
	return id;
}

static int get_attr(struct attrs list, uint16_t type, void *data, int len)
{
	struct attrs value;
	int ret = find_attr(list, type, &value);

	if (ret)
		return ret;
	if (value.len != len)
		return -EPROTO;
	memcpy(data, value.data, len);
	return 0;
}

static int scan_group_id(struct attrs list, uint32_t *id)
{
	static const char scan[] = NL80211_MULTICAST_GROUP_SCAN;
	struct attrs groups, group, name;
	int ret;

	ret = find_attr(list, CTRL_ATTR_MCAST_GROUPS, &groups);
	if (ret)
		return ret;
	while ((ret = next_attr(&groups, &group)) >= 0) {
		if (!find_attr(group, CTRL_ATTR_MCAST_GRP_NAME, &name) &&
		    name.len == sizeof(scan) && !memcmp(name.data, scan, sizeof(scan)))
			return get_attr(group, CTRL_ATTR_MCAST_GRP_ID, id, sizeof(*id));
	}
	return ret;
}

static int request(struct station *s, uint8_t cmd, uint16_t flags)
{
	const struct sockaddr_nl kernel = { .nl_family = AF_NETLINK };
	const uint32_t oui = GOOGLE_OUI, subcmd = WIFI_SUBCMD_GET_FEATURE_SET;
	const uint32_t scan_flags = NL80211_SCAN_FLAG_FLUSH;
	struct message *msg = &s->msg;
	int n;

	memset(msg, 0, sizeof(*msg));
	msg->nl.nlmsg_type = s->family;
	msg->nl.nlmsg_flags = NLM_F_REQUEST | flags;
	msg->nl.nlmsg_seq = ++s->seq;
	msg->nl.nlmsg_len = NLMSG_HDRLEN + GENL_HDRLEN;
	msg->genl.cmd = cmd;
	msg->genl.version = 1;
	if (s->family == GENL_ID_CTRL) {
		put_attr(msg, CTRL_ATTR_FAMILY_NAME, NL80211_GENL_NAME, sizeof(NL80211_GENL_NAME));
	} else {
		put_attr(msg, NL80211_ATTR_IFINDEX, &s->index, sizeof(s->index));
		if (cmd == NL80211_CMD_VENDOR) {
			put_attr(msg, NL80211_ATTR_VENDOR_ID, &oui, sizeof(oui));
			put_attr(msg, NL80211_ATTR_VENDOR_SUBCMD, &subcmd, sizeof(subcmd));
		} else if (cmd == NL80211_CMD_TRIGGER_SCAN) {
			/* Omit SCAN_SSIDS for passive scanning. Expire pre-scan entries. */
			put_attr(msg, NL80211_ATTR_SCAN_FLAGS, &scan_flags, sizeof(scan_flags));
		} else if (cmd == NL80211_CMD_SET_POWER_SAVE) {
			put_attr(msg, NL80211_ATTR_PS_STATE, &s->ps, sizeof(s->ps));
		}
	}
	n = __sysret(__nolibc_syscall6(__NR_sendto, s->fd, msg, msg->nl.nlmsg_len,
				       MSG_DONTWAIT, &kernel, sizeof(kernel)));
	if (n < 0)
		return -errno;
	return n == msg->nl.nlmsg_len ? 0 : -EIO;
}

static long now_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now))
		return -errno;
	return now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int receive(struct station *s, int timeout)
{
	struct pollfd p = { .fd = s->fd, .events = POLLIN };
	struct sockaddr_nl peer;
	int len = sizeof(peer), n;
	long now = now_ms();

	if (now < 0)
		return now;
	if (now >= s->deadline)
		return -ETIMEDOUT;
	if (timeout > s->deadline - now)
		timeout = s->deadline - now;
	n = poll(&p, 1, timeout);
	if (n <= 0)
		return n ? -errno : -ETIMEDOUT;
	n = __sysret(__nolibc_syscall6(__NR_recvfrom, s->fd, &s->msg, sizeof(s->msg),
				       MSG_DONTWAIT | MSG_TRUNC, &peer, &len));
	if (n < 0)
		return -errno;
	if (n > sizeof(s->msg))
		return -EMSGSIZE;
	if (len != sizeof(peer) || peer.nl_pid || !NLMSG_OK(&s->msg.nl, n))
		return -EPROTO;
	return n;
}

static int ack_error(const struct nlmsghdr *nl)
{
	const struct nlmsgerr *err = NLMSG_DATA(nl);

	if (nl->nlmsg_len < NLMSG_LENGTH(sizeof(*err)) || err->error > 0)
		return -EPROTO;
	return err->error;
}

static int query(struct station *s, uint8_t cmd, uint8_t reply)
{
	const struct nlmsghdr *nl = &s->msg.nl;
	int ret = request(s, cmd, 0);

	if (ret)
		return ret;
	ret = receive(s, 2000);
	if (ret < 0)
		return ret;
	if (nl->nlmsg_seq != s->seq)
		return -EPROTO;
	if (nl->nlmsg_type == NLMSG_ERROR)
		return ack_error(nl) ?: -EPROTO;
	if (nl->nlmsg_len < NLMSG_LENGTH(GENL_HDRLEN) ||
	    nl->nlmsg_type != s->family || s->msg.genl.cmd != reply)
		return -EPROTO;
	return 0;
}

static int get_ps(struct station *s, uint32_t *state)
{
	int ret = query(s, NL80211_CMD_GET_POWER_SAVE, NL80211_CMD_GET_POWER_SAVE);

	if (ret)
		return ret;
	return get_attr(msg_attrs(&s->msg.nl), NL80211_ATTR_PS_STATE, state, sizeof(*state));
}

static int set_ps(struct station *s, uint32_t state)
{
	const struct nlmsghdr *nl = &s->msg.nl;
	uint32_t actual;
	int ret;

	s->ps = state;
	ret = request(s, NL80211_CMD_SET_POWER_SAVE, NLM_F_ACK);
	if (ret)
		return ret;
	ret = receive(s, 2000);
	if (ret < 0)
		return ret;
	if (nl->nlmsg_seq != s->seq || nl->nlmsg_type != NLMSG_ERROR)
		return -EPROTO;
	ret = ack_error(nl);
	if (ret)
		return ret;
	ret = get_ps(s, &actual);
	if (ret)
		return ret;
	return actual == state ? 0 : -EIO;
}

/* Check the driver's policy callback. This does not measure power draw. */
static int check_ps(struct station *s)
{
	static const char ok[] = "CPH2201 Wi-Fi power save toggled and restored\n";
	uint32_t saved;
	int ret, restore;

	ret = get_ps(s, &saved);
	if (ret)
		return ret;
	if (saved != NL80211_PS_ENABLED && saved != NL80211_PS_DISABLED)
		return -EPROTO;
	ret = set_ps(s, saved == NL80211_PS_ENABLED ? NL80211_PS_DISABLED : NL80211_PS_ENABLED);
	restore = set_ps(s, saved);
	if (restore || ret)
		return restore ?: ret;
	write(1, ok, sizeof(ok) - 1);
	return 0;
}

static int wait_scan(struct station *s, bool *accepted)
{
	bool done = false;

	/* The multicast notification can race the unicast acknowledgment. */
	while (!*accepted || !done) {
		const struct nlmsghdr *nl = &s->msg.nl;
		int n = receive(s, TEST_TIMEOUT_MS);

		if (n < 0)
			return n;
		for (; NLMSG_OK(nl, n); nl = NLMSG_NEXT(nl, n)) {
			const struct genlmsghdr *genl = NLMSG_DATA(nl);
			int index, ret;

			if (nl->nlmsg_seq == s->seq && nl->nlmsg_type == NLMSG_ERROR) {
				ret = ack_error(nl);
				if (ret)
					return ret;
				*accepted = true;
				continue;
			}
			if (nl->nlmsg_seq || nl->nlmsg_type != s->family ||
			    nl->nlmsg_len < NLMSG_LENGTH(GENL_HDRLEN) ||
			    get_attr(msg_attrs(nl), NL80211_ATTR_IFINDEX, &index, sizeof(index)) ||
			    index != s->index)
				continue;
			if (genl->cmd == NL80211_CMD_SCAN_ABORTED)
				return -ECANCELED;
			if (genl->cmd == NL80211_CMD_NEW_SCAN_RESULTS)
				done = true;
		}
		if (n)
			return -EPROTO;
	}
	return 0;
}

struct bss_count {
	unsigned int band24, band5;
};

static int count_bss(const struct nlmsghdr *nl, int index, struct bss_count *count)
{
	const struct genlmsghdr *genl = NLMSG_DATA(nl);
	struct attrs list, bss;
	uint32_t freq;
	int ifindex;

	if (nl->nlmsg_len < NLMSG_LENGTH(GENL_HDRLEN) ||
	    genl->cmd != NL80211_CMD_NEW_SCAN_RESULTS)
		return -EPROTO;
	list = msg_attrs(nl);
	if (get_attr(list, NL80211_ATTR_IFINDEX, &ifindex, sizeof(ifindex)) ||
	    ifindex != index || find_attr(list, NL80211_ATTR_BSS, &bss) ||
	    get_attr(bss, NL80211_BSS_FREQUENCY, &freq, sizeof(freq)))
		return -EPROTO;
	if (freq >= 2412 && freq <= 2484)
		count->band24++;
	else if (freq >= 4900 && freq < 5925)
		count->band5++;
	else
		return -ERANGE;
	return 0;
}

static int dump_scan(struct station *s, struct bss_count *count)
{
	int ret = request(s, NL80211_CMD_GET_SCAN, NLM_F_DUMP);

	if (ret)
		return ret;
	for (;;) {
		const struct nlmsghdr *nl = &s->msg.nl;
		int n = receive(s, 2000);

		if (n < 0)
			return n;
		for (; NLMSG_OK(nl, n); nl = NLMSG_NEXT(nl, n)) {
			if (nl->nlmsg_seq != s->seq)
				continue;
			if (nl->nlmsg_flags & NLM_F_DUMP_INTR)
				return -EINTR;
			if (nl->nlmsg_type == NLMSG_ERROR)
				return ack_error(nl) ?: -EPROTO;
			if (!(nl->nlmsg_flags & NLM_F_MULTI))
				return -EPROTO;
			if (nl->nlmsg_type == NLMSG_DONE) {
				if (nl->nlmsg_len < NLMSG_LENGTH(sizeof(ret)))
					return -EPROTO;
				memcpy(&ret, NLMSG_DATA(nl), sizeof(ret));
				return ret > 0 ? -EPROTO : ret;
			}
			if (nl->nlmsg_type != s->family)
				return -EPROTO;
			ret = count_bss(nl, s->index, count);
			if (ret)
				return ret;
		}
		if (n)
			return -EPROTO;
	}
}

static int passive_scan(struct station *s, uint32_t group, const char **stage)
{
	struct bss_count count = { 0 };
	bool accepted = false;
	char line[96];
	int ret;

	*stage = "passive scan subscribe";
	if (__sysret(__nolibc_syscall5(__NR_setsockopt, s->fd, SOL_NETLINK,
				       NETLINK_ADD_MEMBERSHIP, &group, sizeof(group))) < 0)
		return -errno;
	*stage = "passive scan trigger";
	ret = request(s, NL80211_CMD_TRIGGER_SCAN, NLM_F_ACK);
	if (ret)
		return ret;
	ret = wait_scan(s, &accepted);
	if (ret) {
		if (accepted) {
			*stage = "passive scan completion";
			if (ret != -ECANCELED)
				request(s, NL80211_CMD_ABORT_SCAN, 0);
		}
		return ret;
	}
	*stage = "passive scan dump";
	ret = dump_scan(s, &count);
	if (ret)
		return ret;
	snprintf(line, sizeof(line), "CPH2201 Wi-Fi passive scan BSS 2.4GHz %u 5GHz %u\n",
		 count.band24, count.band5);
	write(1, line, strlen(line));
	*stage = "passive scan receive";
	return count.band24 || count.band5 ? 0 : -ENODATA;
}

static int check_station(struct station *s, const char **stage, bool opened)
{
	static const char ready[] = "CPH2201 Wi-Fi wlan0 up nl80211 station driver ready\n";
	uint32_t type, phy, vendor_phy, group;
	struct attrs list;
	uint64_t features;
	int ret, group_ret, ifindex;

	*stage = "nl80211 lookup";
	s->family = GENL_ID_CTRL;
	ret = query(s, CTRL_CMD_GETFAMILY, CTRL_CMD_NEWFAMILY);
	if (ret)
		return ret;
	list = msg_attrs(&s->msg.nl);
	ret = get_attr(list, CTRL_ATTR_FAMILY_ID, &s->family, sizeof(s->family));
	if (ret)
		return ret;
	group_ret = scan_group_id(list, &group);
	*stage = "GET_INTERFACE";
	ret = query(s, NL80211_CMD_GET_INTERFACE, NL80211_CMD_NEW_INTERFACE);
	if (ret)
		return ret;
	list = msg_attrs(&s->msg.nl);
	if (get_attr(list, NL80211_ATTR_IFINDEX, &ifindex, sizeof(ifindex)) ||
	    get_attr(list, NL80211_ATTR_IFTYPE, &type, sizeof(type)) ||
	    get_attr(list, NL80211_ATTR_WIPHY, &phy, sizeof(phy)) ||
	    ifindex != s->index || type != NL80211_IFTYPE_STATION)
		return -EPROTO;

	/*
	 * Gen4m registers wlan0 before u4ReadyFlag is set. This read-only
	 * query returns EFAULT until the adapter initialization finishes.
	 */
	*stage = "driver readiness";
	for (int i = 0; ; i++) {
		ret = query(s, NL80211_CMD_VENDOR, NL80211_CMD_VENDOR);
		if (ret != -EFAULT || i >= 20)
			break;
		msleep(100);
	}
	if (ret)
		return ret;
	list = msg_attrs(&s->msg.nl);
	if (get_attr(list, NL80211_ATTR_WIPHY, &vendor_phy, sizeof(vendor_phy)) ||
	    get_attr(list, NL80211_ATTR_VENDOR_DATA, &features, sizeof(features)) ||
	    vendor_phy != phy || !features)
		return -EPROTO;
	write(1, ready, sizeof(ready) - 1);
	if (opened) {
		*stage = "power save";
		ret = check_ps(s);
		if (ret)
			return ret;
	}
	*stage = "passive scan group";
	if (group_ret)
		return group_ret;
	return passive_scan(s, group, stage);
}

int main(void)
{
	static const char down[] = "CPH2201 Wi-Fi wlan0 returned down\n";
	static struct station station;
	struct ifreq req = { .name = "wlan0" };
	const char *stage = "clock";
	int fd, ret;
	short flags;
	char msg[128];

	station.deadline = now_ms();
	if (station.deadline < 0) {
		ret = station.deadline;
		goto report;
	}
	station.deadline += TEST_TIMEOUT_MS;
	stage = "socket";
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
	station.fd = fd;
	station.index = req.index;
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
		ret = check_station(&station, &stage, !(flags & IFF_UP));
	if (!(flags & IFF_UP)) {
		req.flags = flags;
		if (ioctl(fd, SIOCSIFFLAGS, &req) < 0 || ioctl(fd, SIOCGIFFLAGS, &req) < 0) {
			stage = "restore flags";
			ret = -errno;
		} else if (req.flags & IFF_UP) {
			stage = "restore flags";
			ret = -EIO;
		} else if (!ret) {
			write(1, down, sizeof(down) - 1);
		}
	}
out:
	close(fd);
report:
	if (ret) {
		snprintf(msg, sizeof(msg), "CPH2201 Wi-Fi %s failed errno %d\n", stage, -ret);
		write(1, msg, strlen(msg));
	}
	return !!ret;
}
