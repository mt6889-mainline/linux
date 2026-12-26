// SPDX-License-Identifier: GPL-2.0-only
/* RAM-only PID 1. No block device is opened. */
#include <nolibc.h>
#include <asm/termbits.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/rtc.h>
#include <sound/asound.h>
#include <drm/panfrost_drm.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static char *env[] = {
	"PATH=/bin", "HOME=/", "TERM=vt100",
	"TERMINFO=/etc/terminfo", "TMPDIR=/run", "PS1=reno5pro# ", "HISTFILE=/dev/null", NULL, NULL
};

static int put(const char *path, const char *s)
{
	int fd = open(path, O_WRONLY);
	int len = strlen(s), ret;

	if (fd < 0)
		return -1;
	ret = write(fd, s, len);
	close(fd);
	return ret == len ? 0 : -1;
}

static void setup_transfer(void)
{
	char *const args[] = { "transfer", "init", TIMEOUT ? "timed" : "shell", NULL };
	int status;
	pid_t pid;

	if (access("/bin/transfer", X_OK))
		return;
	pid = fork();
	if (!pid) {
		execve("/bin/transfer", args, env);
		_exit(127);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || status)
		put("/dev/kmsg", "CPH2201 USB RAM disk unavailable, keeping ACM\n");
}

static int gadget(const char *product, const char *status)
{
	struct dirent ent, *result;
	DIR *dir;

	if (mount("configfs", "/sys/kernel/config", "configfs", 0, NULL) ||
	    chdir("/sys/kernel/config/usb_gadget") || mkdir("reno", 0755) ||
	    chdir("reno") || put("idVendor", "0x0525") || put("idProduct", "0xa4a7") ||
	    mkdir("strings/0x409", 0755) || put("strings/0x409/manufacturer", status) ||
	    put("strings/0x409/product", product) || put("strings/0x409/serialnumber", "CPH2201") ||
	    mkdir("configs/c.1", 0755) || mkdir("functions/acm.usb0", 0755) ||
	    symlink("/sys/kernel/config/usb_gadget/reno/functions/acm.usb0",
		    "configs/c.1/acm.usb0"))
		return -1;
	setup_transfer();
	for (int i = 0; i < 100; i++) {
		dir = opendir("/sys/class/udc");
		if (dir) {
			while (!readdir_r(dir, &ent, &result) && result) {
				if (ent.d_name[0] != '.' && !put("UDC", ent.d_name)) {
					closedir(dir);
					return 0;
				}
			}
			closedir(dir);
		}
		msleep(100);
	}
	return -1;
}

static int run_shell(void)
{
	char *const args[] = { "bash", "--noprofile", "--norc", "-i", NULL };
	struct termios t;
	int fd;

	setsid();
	fd = open("/dev/ttyGS0", O_RDWR | O_NOCTTY);
	if (fd < 0)
		return 1;
	ioctl(fd, TIOCSCTTY, 0);
	if (!ioctl(fd, TCGETS, &t)) {
		t.c_iflag = ICRNL;
		t.c_oflag = OPOST | ONLCR;
		t.c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK;
		ioctl(fd, TCSETS, &t);
	}
	for (int i = 0; i < 3; i++)
		dup2(fd, i);
	if (fd > 2)
		close(fd);
	puts("CPH2201 RAM console. Try uname -a and dmesg. Exit returns to LK.");
	execve("/bin/bash", args, env);
	return 127;
}

/* FNV-1a over each 80x80 ARGB logo, followed by a sample of the VT. */
static void check_display(void)
{
	struct fb_fix_screeninfo fix;
	unsigned int line[1152], hash[8], ink = 0, logos = 0;
	int fd = open("/dev/fb0", O_RDONLY);
	char report[128];

	if (fd < 0)
		return;
	if (ioctl(fd, FBIOGET_FSCREENINFO, &fix) || fix.line_length < 1080 * 4 ||
	    fix.line_length > sizeof(line)) {
		close(fd);
		return;
	}
	for (int i = 0; i < 8; i++)
		hash[i] = 2166136261U;
	for (int y = 0; y < 480; y++) {
		if (read(fd, line, fix.line_length) != fix.line_length) {
			close(fd);
			return;
		}
		if (y < 80) {
			for (int i = 0; i < 8; i++)
				for (int x = 0; x < 80; x++)
					hash[i] = (hash[i] ^ (line[88 * i + x] | 0xff000000U)) * 16777619U;
		} else if (y >= 96) {
			for (int x = 0; x < 1072; x++)
				ink += !!(line[x] & 0xffffff);
		}
	}
	close(fd);
	for (int i = 0; i < 8; i++)
		logos += hash[i] == 0x642ef53eU;
	snprintf(report, sizeof(report),
		 "CPH2201 fb0: %u Tux matches, first %x, %u lit VT pixels\n",
		 logos, hash[0], ink);
	put("/dev/kmsg", report);
}

static void check_vblank(int fd, unsigned int id)
{
	struct drm_crtc_get_sequence start = { .crtc_id = id }, end = start;
	char line[96];

	put("/dev/kmsg", "CPH2201 checking DRM vblank\n");
	if (ioctl(fd, DRM_IOCTL_CRTC_GET_SEQUENCE, &start) || !start.active)
		return;
	msleep(120);
	if (ioctl(fd, DRM_IOCTL_CRTC_GET_SEQUENCE, &end) || !end.active ||
	    end.sequence <= start.sequence || end.sequence_ns <= start.sequence_ns)
		return;
	snprintf(line, sizeof(line), "CPH2201 DRM vblank %lu intervals in %lu us\n",
		 (unsigned long)(end.sequence - start.sequence),
		 (unsigned long)(end.sequence_ns - start.sequence_ns) / 1000);
	put("/dev/kmsg", line);
}

static void check_kms(void)
{
	for (int i = 0; i < 4; i++) {
		unsigned int crtc_id, connector_id;
		struct drm_mode_card_res res = {
			.crtc_id_ptr = (uintptr_t)&crtc_id,
			.connector_id_ptr = (uintptr_t)&connector_id,
			.count_crtcs = 1, .count_connectors = 1,
		};
		struct drm_mode_get_connector conn = { 0 };
		struct drm_mode_crtc crtc = { 0 };
		char path[32], line[128];
		int fd;

		snprintf(path, sizeof(path), "/dev/dri/card%d", i);
		fd = open(path, O_RDWR);
		if (fd < 0)
			continue;
		if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) ||
		    res.count_crtcs != 1 || res.count_connectors != 1)
			goto next;
		conn.connector_id = connector_id;
		crtc.crtc_id = crtc_id;
		if (!ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) &&
		    conn.connector_type == DRM_MODE_CONNECTOR_DSI && conn.connection == 1 &&
		    !ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &crtc) && crtc.mode_valid && crtc.fb_id) {
			snprintf(line, sizeof(line), "CPH2201 KMS DSI %ux%u clock %u kHz fb %u\n",
				 crtc.mode.hdisplay, crtc.mode.vdisplay, crtc.mode.clock, crtc.fb_id);
			put("/dev/kmsg", line);
			if (TIMEOUT && VENDOR_DISPLAY)
				check_vblank(fd, crtc_id);
		}
next:
		close(fd);
	}
}

/* Read sysfs only. Block devices and filesystems stay untouched. */
static void report_class(const char *class, const char *attr)
{
	struct dirent ent, *result;
	char path[384], value[80], line[192];
	DIR *dir;
	int fd, n;

	snprintf(path, sizeof(path), "/sys/class/%s", class);
	dir = opendir(path);
	if (!dir)
		return;
	while (!readdir_r(dir, &ent, &result) && result) {
		if (ent.d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/sys/class/%s/%s/%s", class, ent.d_name, attr);
		fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		n = read(fd, value, sizeof(value) - 1);
		close(fd);
		if (n <= 0)
			continue;
		value[n] = 0;
		snprintf(line, sizeof(line), "CPH2201 %s/%s %s", ent.d_name, attr, value);
		put("/dev/kmsg", line);
	}
	closedir(dir);
}

static void report_driver(const char *driver)
{
	struct dirent ent, *result;
	char path[384], line[384];
	DIR *dir;

	snprintf(path, sizeof(path), "/sys/bus/platform/drivers/%s", driver);
	dir = opendir(path);
	if (!dir)
		return;
	while (!readdir_r(dir, &ent, &result) && result) {
		if (ent.d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/sys/bus/platform/drivers/%s/%s/driver",
			 driver, ent.d_name);
		if (access(path, F_OK))
			continue;
		snprintf(line, sizeof(line), "CPH2201 %s bound to %s\n", driver, ent.d_name);
		put("/dev/kmsg", line);
	}
	closedir(dir);
}

static void report_vbus(void)
{
	char path[96], value[64], line[96];
	int fd, n;

	for (int i = 0; i < 16; i++) {
		snprintf(path, sizeof(path), "/sys/bus/iio/devices/iio:device%d/name", i);
		fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		n = read(fd, value, sizeof(value) - 1);
		close(fd);
		if (n < 10 || memcmp(value, "mt6360-adc", 10))
			continue;
		snprintf(path, sizeof(path),
			 "/sys/bus/iio/devices/iio:device%d/in_voltage1_raw", i);
		fd = open(path, O_RDONLY);
		if (fd < 0)
			return;
		n = read(fd, value, sizeof(value) - 1);
		close(fd);
		if (n <= 0)
			return;
		value[n] = 0;
		/* MT6360 VBUSDIV5 has a 6250 uV step. */
		snprintf(line, sizeof(line), "CPH2201 MT6360 VBUS %d mV\n",
			 atoi(value) * 6250 / 1000);
		put("/dev/kmsg", line);
		return;
	}
}

static void check_mixer(void)
{
	struct snd_ctl_elem_list elems = { 0 };
	char msg[96];
	int fd = open("/dev/snd/controlC0", O_RDONLY);

	if (fd < 0)
		return;
	if (!ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &elems)) {
		snprintf(msg, sizeof(msg), "CPH2201 ALSA controlC0: %u controls\n", elems.count);
		put("/dev/kmsg", msg);
	}
	close(fd);
}

static void report_pcm(void)
{
	char text[256];
	int n, fd = open("/proc/asound/pcm", O_RDONLY);

	if (fd < 0)
		return;
	n = read(fd, text, sizeof(text) - 1);
	close(fd);
	if (n > 0) {
		text[n] = 0;
		put("/dev/kmsg", text);
	}
}

static int read_value(const char *path, char *value, size_t size)
{
	int fd = open(path, O_RDONLY);
	int n;

	if (fd < 0)
		return -1;
	n = read(fd, value, size - 1);
	close(fd);
	if (n <= 0)
		return -1;
	value[n - (value[n - 1] == '\n')] = 0;
	return 0;
}

/* Read the PMIC selector without changing the caller's policy directory. */
static void report_voltage(const char *phase, const char *rail)
{
	struct dirent ent, *result;
	DIR *dir = opendir("/sys/class/regulator");
	char path[320], name[48], voltage[32], line[128];

	if (!dir)
		return;
	while (!readdir_r(dir, &ent, &result) && result) {
		if (ent.d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/sys/class/regulator/%s/name", ent.d_name);
		if (read_value(path, name, sizeof(name)) || strcmp(name, rail))
			continue;
		snprintf(path, sizeof(path), "/sys/class/regulator/%s/microvolts", ent.d_name);
		if (!read_value(path, voltage, sizeof(voltage))) {
			snprintf(line, sizeof(line), "CPH2201 %s %s selector %s uV\n",
				 phase, rail, voltage);
			put("/dev/kmsg", line);
		}
		snprintf(path, sizeof(path), "/sys/class/regulator/%s/state", ent.d_name);
		if (!read_value(path, voltage, sizeof(voltage))) {
			snprintf(line, sizeof(line), "CPH2201 %s %s state %s\n",
				 phase, rail, voltage);
			put("/dev/kmsg", line);
		}
		break;
	}
	closedir(dir);
}

/* Follow the CPH2201 builtin_Mic_Mic1 route. Never read or save PCM data. */
static void check_capture(void)
{
	static const struct {
		const char *name;
		const char *item;
	} route[] = {
		{ "PGA_L_Mux", "AIN0" },
		{ "ADC_L_Mux", "Left Preamplifier" },
		{ "UL_SRC_MUX", "AMIC" },
		{ "MISO0_MUX", "UL1_CH1" },
		{ "MISO1_MUX", "UL1_CH1" },
		{ "AIF Out Mux", "Normal Path" },
		{ "ADDA_UL_Mux", "MTKAIF" },
		{ "UL1_CH1 ADDA_UL_CH1", NULL },
		{ "UL1_CH2 ADDA_UL_CH2", NULL },
	};
	struct snd_ctl_elem_value saved[ARRAY_SIZE(route)];
	struct snd_pcm_hw_params hw = { .rmask = ~0U };
	struct snd_pcm_status status = { 0 };
	const char *step = "control";
	char msg[160];
	int ctl, pcm = -1, n = 0, err;

	put("/dev/kmsg", "CPH2201 checking MT6359 capture path\n");
	ctl = open("/dev/snd/controlC0", O_RDWR);
	if (ctl < 0)
		goto out;
	for (unsigned int i = 0; i < ARRAY_SIZE(route); i++) {
		struct snd_ctl_elem_info info = { .id.iface = SNDRV_CTL_ELEM_IFACE_MIXER };
		struct snd_ctl_elem_value value = { 0 };

		step = route[i].name;
		snprintf((char *)info.id.name, sizeof(info.id.name), "%s", step);
		if (ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_INFO, &info))
			goto out;
		value.id = info.id;
		if (ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_READ, &value))
			goto out;
		saved[n] = value;
		if (route[i].item && info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
			unsigned int item;

			for (item = 0; item < info.value.enumerated.items; item++) {
				info.value.enumerated.item = item;
				if (ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_INFO, &info))
					goto out;
				if (!strcmp(info.value.enumerated.name, route[i].item))
					break;
			}
			if (item == info.value.enumerated.items) {
				errno = EINVAL;
				goto out;
			}
			value.value.enumerated.item[0] = item;
		} else if (!route[i].item && info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN) {
			value.value.integer.value[0] = 1;
		} else {
			errno = EINVAL;
			goto out;
		}
		if (ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_WRITE, &value) < 0)
			goto out;
		n++;
	}
	step = "open";
	pcm = open("/dev/snd/pcmC0D1c", O_RDONLY | O_NONBLOCK);
	if (pcm < 0)
		goto out;
	hw.masks[SNDRV_PCM_HW_PARAM_ACCESS].bits[0] = 1U << SNDRV_PCM_ACCESS_RW_INTERLEAVED;
	hw.masks[SNDRV_PCM_HW_PARAM_FORMAT].bits[0] = 1U << SNDRV_PCM_FORMAT_S16_LE;
	hw.masks[SNDRV_PCM_HW_PARAM_SUBFORMAT].bits[0] = 1U << SNDRV_PCM_SUBFORMAT_STD;
	for (int i = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL;
	     i <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; i++) {
		struct snd_interval *v = &hw.intervals[i - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];

		v->max = ~0U;
		if (i == SNDRV_PCM_HW_PARAM_CHANNELS)
			v->min = v->max = 2;
		if (i == SNDRV_PCM_HW_PARAM_RATE)
			v->min = v->max = 48000;
		if (i == SNDRV_PCM_HW_PARAM_PERIOD_SIZE)
			v->min = v->max = 1024;
		if (i == SNDRV_PCM_HW_PARAM_PERIODS)
			v->min = v->max = 8;
	}
	step = "hw_params";
	if (ioctl(pcm, SNDRV_PCM_IOCTL_HW_PARAMS, &hw))
		goto out;
	step = "prepare";
	if (ioctl(pcm, SNDRV_PCM_IOCTL_PREPARE, 0))
		goto out;
	step = "start";
	if (ioctl(pcm, SNDRV_PCM_IOCTL_START, 0))
		goto out;
	msleep(60);
	report_voltage("capture", "vaud18");
	step = "status";
	if (ioctl(pcm, SNDRV_PCM_IOCTL_STATUS, &status))
		goto out;
	snprintf(msg, sizeof(msg), "CPH2201 MT6359 capture state %d frames %lu\n",
		 status.state, (unsigned long)status.hw_ptr);
	put("/dev/kmsg", msg);
	step = NULL;
out:
	err = errno;
	if (pcm >= 0) {
		ioctl(pcm, SNDRV_PCM_IOCTL_DROP, 0);
		close(pcm);
	}
	while (n > 0)
		if (ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_WRITE, &saved[--n]) < 0)
			put("/dev/kmsg", "CPH2201 capture route restore failed\n");
	if (ctl >= 0)
		close(ctl);
	if (step) {
		snprintf(msg, sizeof(msg), "CPH2201 MT6359 capture failed at %s errno %d\n",
			 step, err);
		put("/dev/kmsg", msg);
	}
}

/* The policy workqueue applies scaling_min_freq changes asynchronously. */
static int wait_policy_value(const char *attr, const char *expected)
{
	char value[32];

	for (int i = 0; i < 50; i++) {
		if (read_value(attr, value, sizeof(value)))
			return -1;
		if (!strcmp(value, expected))
			return 0;
		msleep(5);
	}
	return -1;
}

static int check_middle_rate(int cpu)
{
	const char *target = cpu ? "547499" : "1343249";
	char saved[32], line[96];
	int ret;

	put("/dev/kmsg", "CPH2201 checking intermediate CPU rate\n");
	if (read_value("scaling_min_freq", saved, sizeof(saved)) ||
	    put("scaling_min_freq", target))
		return -1;
	ret = wait_policy_value("cpuinfo_cur_freq", target);
	if (!ret) {
		snprintf(line, sizeof(line), "CPH2201 policy%d intermediate %s kHz\n",
			 cpu, target);
		put("/dev/kmsg", line);
		report_voltage("intermediate", cpu ? "6_vbuck1" : "6_vbuck3");
	}
	if (put("scaling_min_freq", saved) ||
	    wait_policy_value("scaling_min_freq", saved) ||
	    wait_policy_value("cpuinfo_cur_freq", saved)) {
		put("/dev/kmsg", "CPH2201 CPUFreq minimum restore failed\n");
		return -1;
	}
	return ret;
}

static void check_cpufreq(int cpu)
{
	char path[96], governor[32], low[32], high[32], line[192], transitions[32];
	char min[32], max[32], restored[32];
	int failed;

	snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpufreq/policy%d", cpu);
	if (chdir(path))
		return;
	if (read_value("scaling_governor", governor, sizeof(governor)) ||
	    read_value("cpuinfo_min_freq", min, sizeof(min)) ||
	    read_value("cpuinfo_max_freq", max, sizeof(max)))
		goto out;
	if (TIMEOUT) {
		failed = put("scaling_governor", "powersave") ||
			 read_value("cpuinfo_cur_freq", low, sizeof(low));
		if (!failed && !cpu)
			report_voltage("powersave", "6_vbuck3");
		failed = failed || check_middle_rate(cpu) ||
			 put("scaling_governor", "performance") ||
			 read_value("cpuinfo_cur_freq", high, sizeof(high));
		if (!failed && !cpu)
			report_voltage("performance", "6_vbuck3");
		if (put("scaling_governor", governor) ||
		    read_value("scaling_governor", restored, sizeof(restored)) ||
		    strcmp(governor, restored) || failed || strcmp(low, min) ||
		    strcmp(high, max) || !strcmp(low, high)) {
			put("/dev/kmsg", "CPH2201 CPUFreq transition failed\n");
			goto out;
		}
	}
	if (!read_value("stats/total_trans", transitions, sizeof(transitions))) {
		snprintf(line, sizeof(line),
			 "CPH2201 policy%d %s %s-%s kHz governor %s transitions %s\n",
			 cpu, TIMEOUT ? "verified" : "range", min, max, governor, transitions);
		put("/dev/kmsg", line);
	}
out:
	chdir("/");
}

static void report_idle(void)
{
	char path[128], name[32], usage[32], rejected[32], line[160];

	for (int cpu = 0; cpu < 8; cpu++) {
		for (int state = 1; state < 4; state++) {
			snprintf(path, sizeof(path),
				 "/sys/devices/system/cpu/cpu%d/cpuidle/state%d", cpu, state);
			if (chdir(path))
				break;
			if (read_value("name", name, sizeof(name)) ||
			    read_value("usage", usage, sizeof(usage)) ||
			    read_value("rejected", rejected, sizeof(rejected)))
				continue;
			snprintf(line, sizeof(line), "CPH2201 cpu%d %s entries %s rejected %s\n",
				 cpu, name, usage, rejected);
			put("/dev/kmsg", line);
		}
	}
	chdir("/");
}

static void report_rails(void)
{
	struct dirent ent, *result;
	char path[320], name[48], voltage[32], state[32], line[160];
	DIR *dir = opendir("/sys/class/regulator");

	if (!dir)
		return;
	while (!readdir_r(dir, &ent, &result) && result) {
		if (ent.d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/sys/class/regulator/%s", ent.d_name);
		if (chdir(path) || read_value("name", name, sizeof(name)))
			continue;
		if (read_value("microvolts", voltage, sizeof(voltage)) ||
		    read_value("state", state, sizeof(state)))
			continue;
		snprintf(line, sizeof(line), "CPH2201 %s %s uV %s\n", name, voltage, state);
		put("/dev/kmsg", line);
	}
	closedir(dir);
	chdir("/");
}

/* Valhall JM WRITE_VALUE, as described in Mesa's panfrost/genxml/v7.xml. */
static void check_gpu_job(int fd, const struct drm_panfrost_create_bo *bo)
{
	struct drm_panfrost_mmap_bo map = { .handle = bo->handle };
	struct drm_panfrost_submit submit = {
		.jc = bo->offset,
		.bo_handles = (uintptr_t)&bo->handle,
		.bo_handle_count = 1,
	};
	struct drm_panfrost_wait_bo wait = { .handle = bo->handle };
	const unsigned int pattern = 0x68859080;
	unsigned long long dst = bo->offset + 128;
	volatile unsigned int *job;
	struct timespec now;
	char line[128];

	if (ioctl(fd, DRM_IOCTL_PANFROST_MMAP_BO, &map))
		goto fail;
	job = mmap(NULL, bo->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, map.offset);
	if (job == MAP_FAILED)
		goto fail;

	/* A single 64-bit job and a separate result in the same private BO. */
	job[0] = 0;
	job[4] = (1U << 16) | (2U << 1) | 1U;
	job[8] = dst;
	job[9] = dst >> 32;
	job[10] = 6; /* Immediate 32 */
	job[12] = pattern;
	job[32] = 0;
	if (clock_gettime(CLOCK_MONOTONIC, &now))
		goto unmap;
	wait.timeout_ns = (now.tv_sec + 2LL) * 1000000000 + now.tv_nsec;
	if (ioctl(fd, DRM_IOCTL_PANFROST_SUBMIT, &submit) ||
	    ioctl(fd, DRM_IOCTL_PANFROST_WAIT_BO, &wait))
		goto unmap;
	if (job[0] == 1 && job[32] == pattern)
		put("/dev/kmsg", "CPH2201 Panfrost WRITE_VALUE passed\n");
	else {
		snprintf(line, sizeof(line), "CPH2201 Panfrost job status %#x result %#x\n",
			 job[0], job[32]);
		put("/dev/kmsg", line);
	}
	munmap((void *)job, bo->size);
	return;
unmap:
	munmap((void *)job, bo->size);
fail:
	snprintf(line, sizeof(line), "CPH2201 Panfrost job failed errno %d\n", errno);
	put("/dev/kmsg", line);
}

static void check_gpu_rates(int fd, const struct drm_panfrost_create_bo *bo)
{
	const char *governors[] = { "performance", "powersave" };
	char path[64], governor[48], power[16], freq[32], info[2048], line[160];
	const char *clock;

	if (chdir("/sys/class/devfreq/13000000.gpu"))
		return;
	if (read_value("governor", governor, sizeof(governor)) ||
	    read_value("device/power/control", power, sizeof(power)) ||
	    put("device/power/control", "on"))
		goto out;
	snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", fd);
	for (int i = 0; i < 2; i++) {
		if (put("governor", governors[i]) || read_value("cur_freq", freq, sizeof(freq)))
			break;
		check_gpu_job(fd, bo);
		report_voltage(governors[i], "7_vbuck1");
		report_voltage(governors[i], "vsram_others");
		if (read_value(path, info, sizeof(info)))
			break;
		clock = strstr(info, "drm-curfreq-");
		if (!clock || !(clock = strchr(clock, '\t')))
			break;
		snprintf(line, sizeof(line), "CPH2201 GPU %s target %s Hz clock %lu Hz\n",
			 governors[i], freq, strtoul(clock + 1, NULL, 10));
		put("/dev/kmsg", line);
	}
	if (put("governor", governor))
		put("/dev/kmsg", "CPH2201 GPU governor restore failed\n");
	if (put("device/power/control", power))
		put("/dev/kmsg", "CPH2201 GPU runtime PM restore failed\n");
out:
	chdir("/");
}

static void check_gpu(void)
{
	struct drm_panfrost_get_param id = { .param = DRM_PANFROST_PARAM_GPU_PROD_ID };
	struct drm_panfrost_get_param cores = { .param = DRM_PANFROST_PARAM_SHADER_PRESENT };
	struct drm_panfrost_get_param ts = { .param = DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP };
	struct drm_panfrost_create_bo bo = { .size = 4096, .flags = PANFROST_BO_NOEXEC };
	char line[160], state[32];
	unsigned long long first;
	int fd = open("/dev/dri/renderD128", O_RDWR);

	if (fd < 0) {
		put("/dev/kmsg", "CPH2201 no DRM render node\n");
		return;
	}
	if (ioctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &id) ||
	    ioctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &cores))
		goto fail;
	snprintf(line, sizeof(line), "CPH2201 Panfrost product %#x shader mask %#x\n",
		 (unsigned int)id.value, (unsigned int)cores.value);
	put("/dev/kmsg", line);
	if (id.value != 0x9080)
		goto out;
	if (ioctl(fd, DRM_IOCTL_PANFROST_CREATE_BO, &bo) || !bo.offset ||
	    ioctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &ts))
		goto fail;
	first = ts.value;
	msleep(250);
	if (!read_value("/sys/class/drm/renderD128/device/power/runtime_status",
			state, sizeof(state))) {
		snprintf(line, sizeof(line), "CPH2201 Panfrost runtime %s\n", state);
		put("/dev/kmsg", line);
	}
	if (ioctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &ts))
		goto fail;
	if (first && ts.value > first)
		put("/dev/kmsg", "CPH2201 Panfrost buffer and timestamp passed\n");
	else
		put("/dev/kmsg", "CPH2201 Panfrost timestamp stalled\n");
	if (TIMEOUT) {
		check_gpu_job(fd, &bo);
		check_gpu_rates(fd, &bo);
	}
	goto out;
fail:
	snprintf(line, sizeof(line), "CPH2201 Panfrost ioctl failed errno %d\n", errno);
	put("/dev/kmsg", line);
out:
	close(fd);
}

/* A relative wakealarm fails with EBUSY if firmware left an alarm armed. */
static int check_alarm(void)
{
	unsigned long event;
	char line[96];
	int fd = open("/dev/rtc0", O_RDONLY | O_NONBLOCK);
	int ret = -1;

	if (fd < 0)
		return -1;
	if (put("/sys/class/rtc/rtc0/wakealarm", "+3")) {
		snprintf(line, sizeof(line), "CPH2201 RTC wakealarm write failed errno %d\n",
			 errno);
		put("/dev/kmsg", line);
		goto out;
	}
	for (int i = 0; i < 50; i++) {
		msleep(100);
		if (read(fd, &event, sizeof(event)) == sizeof(event) && (event & RTC_AF)) {
			ret = 0;
			break;
		}
	}
	if (ret)
		put("/sys/class/rtc/rtc0/wakealarm", "0");
out:
	close(fd);
	return ret;
}

/* CLOCK_MONOTONIC excludes sleep, CLOCK_BOOTTIME includes it. */
static long sleep_ms(void)
{
	struct timespec boot, mono;

	if (clock_gettime(CLOCK_BOOTTIME, &boot) || clock_gettime(CLOCK_MONOTONIC, &mono))
		return -1;
	return (boot.tv_sec - mono.tv_sec) * 1000 + (boot.tv_nsec - mono.tv_nsec) / 1000000;
}

static void check_rtc_sleep(bool deep)
{
	const char *mode = deep ? "deep" : "s2idle";
	char line[128], model[64], irq[32] = "unknown";
	unsigned long event;
	long before, after;
	int fd, ret;

	if (read_value("/sys/block/sdc/device/model", model, sizeof(model)) ||
	    !strstr(model, "KLUEG8UHDB-C2D1"))
		return;
	fd = open("/dev/rtc0", O_RDONLY | O_NONBLOCK);
	if (fd < 0)
		return;
	before = sleep_ms();
	if (before < 0 || put("/sys/class/rtc/rtc0/wakealarm", "+5"))
		goto out;
	ret = put("/sys/power/state", deep ? "mem" : "freeze");
	after = sleep_ms();
	read_value("/sys/power/pm_wakeup_irq", irq, sizeof(irq));
	msleep(100);
	if (ret || after - before < 3000 ||
	    read(fd, &event, sizeof(event)) != sizeof(event) || !(event & RTC_AF)) {
		put("/sys/class/rtc/rtc0/wakealarm", "0");
		snprintf(line, sizeof(line), "CPH2201 %s wake check failed after %ld ms IRQ %s\n",
			 mode, after - before, irq);
		put("/dev/kmsg", line);
	} else {
		snprintf(line, sizeof(line), "CPH2201 %s RTC wake after %ld ms IRQ %s\n",
			 mode, after - before, irq);
		put("/dev/kmsg", line);
	}
out:
	close(fd);
}

/* Exercise secondary CPU hotplug and syscore before entering firmware. */
static void check_deep(void)
{
	char buf[64];
	int ret;

	if (put("/sys/power/mem_sleep", "deep"))
		goto fail;
	if (read_value("/sys/power/mem_sleep", buf, sizeof(buf)) || !strstr(buf, "[deep]") ||
	    put("/sys/power/pm_test", "core"))
		goto restore;
	ret = put("/sys/power/state", "mem");
	if (put("/sys/power/pm_test", "none") || ret ||
	    read_value("/sys/devices/system/cpu/online", buf, sizeof(buf)) || strcmp(buf, "0-7"))
		goto restore;
	put("/dev/kmsg", "CPH2201 deep core test returned CPUs 0-7\n");
	put("/dev/tty1", "Core test complete. RTC sleep in 2 seconds.\n");
	msleep(2000);
	check_rtc_sleep(true);
	if (!put("/sys/power/mem_sleep", "s2idle") &&
	    !read_value("/sys/devices/system/cpu/online", buf, sizeof(buf)) && !strcmp(buf, "0-7")) {
		put("/dev/kmsg", "CPH2201 restored s2idle CPUs 0-7\n");
		return;
	}
	goto fail;
restore:
	put("/sys/power/mem_sleep", "s2idle");
fail:
	put("/dev/kmsg", "CPH2201 deep suspend test failed\n");
}

static void check_sleep(void)
{
	char line[128], modes[64];
	int ret;

	if (!read_value("/sys/power/mem_sleep", modes, sizeof(modes))) {
		snprintf(line, sizeof(line), "CPH2201 sleep modes %s\n", modes);
		put("/dev/kmsg", line);
	}
	if (check_alarm()) {
		put("/dev/kmsg", "CPH2201 RTC alarm unavailable\n");
		return;
	}
	put("/dev/kmsg", "CPH2201 RTC alarm interrupt received\n");
	if (TEST_DEEP) {
		check_deep();
		return;
	}
	if (VENDOR_DISPLAY && !(TEST_S2IDLE || TEST_DEEP)) {
		put("/dev/kmsg", "CPH2201 continuous display test\n");
		return;
	}
	/* Exercise driver callbacks without actually entering sleep. */
	if (put("/sys/power/pm_test", "devices"))
		return;
	ret = put("/sys/power/state", "freeze");
	if (put("/sys/power/pm_test", "none") || ret) {
		put("/dev/kmsg", "CPH2201 device suspend test failed\n");
		return;
	}
	put("/dev/kmsg", "CPH2201 device suspend test returned\n");
	if (TEST_S2IDLE) {
		if (VENDOR_DISPLAY) {
			put("/dev/tty1", "First wake complete. RTC sleep in 2 seconds.\n");
			msleep(2000);
		}
		check_rtc_sleep(false);
	}
}

static void report_power(void)
{
	report_class("power_supply", "status");
	report_class("power_supply", "voltage_now");
	report_class("power_supply", "current_now");
	report_class("power_supply", "temp");
	report_class("power_supply", "input_current_limit");
	report_class("power_supply", "constant_charge_current");
	report_class("power_supply", "charge_term_current");
}

static void report_video_device(unsigned int base, bool larb, bool cycle)
{
	const char *driver = larb ? "mtk-smi-larb-legacy" : "clk-mt6885-vcodec";
	const char *device = larb ? "smi-larb" : "clock-controller";
	const char *name = larb ? "larb" : "clock";
	char path[128], state[32], line[96];

	snprintf(path, sizeof(path), "/sys/bus/platform/drivers/%s/%x.%s/power",
		 driver, base, device);
	if (chdir(path))
		return;
	if (cycle && !read_value("control", state, sizeof(state)) && !strcmp(state, "auto")) {
		int failed;

		failed = put("control", "on") ||
			 read_value("runtime_status", state, sizeof(state)) ||
			 strcmp(state, "active");
		if (put("control", "auto") || failed) {
			snprintf(line, sizeof(line), "CPH2201 video %s cycle failed at %x\n",
				 name, base);
			put("/dev/kmsg", line);
			return;
		}
		snprintf(line, sizeof(line), "CPH2201 video %s %x resumed\n", name, base);
		put("/dev/kmsg", line);
		msleep(50);
	}
	if (read_value("runtime_status", state, sizeof(state)))
		return;
	snprintf(line, sizeof(line), "CPH2201 video %s %x %s\n", name, base, state);
	put("/dev/kmsg", line);
}

static void report_video_power(bool cycle)
{
	static const unsigned int clocks[] = { 0x1600f000, 0x1602f000, 0x17000000, 0x17800000 };
	static const unsigned int larbs[] = { 0x1600d000, 0x1602e000, 0x17010000, 0x17810000 };

	if (VENDOR_DISPLAY) {
		put("/dev/kmsg", "CPH2201 checking video larbs on MM and MDP\n");
		for (unsigned int i = 0; i < ARRAY_SIZE(larbs); i++)
			report_video_device(larbs[i], true, cycle);
	}
	put("/dev/kmsg", "CPH2201 checking video clocks\n");
	if (cycle)
		put("/dev/kmsg", "CPH2201 cycling video clocks\n");
	for (unsigned int i = 0; i < ARRAY_SIZE(clocks); i++)
		report_video_device(clocks[i], false, cycle);
	chdir("/");
}

static void report_hardware(void)
{
	report_driver(VENDOR_DISPLAY ? "mtk_cmdq_mbox" : "mtk_cmdq");
	report_class("backlight", "brightness");
	if (TIMEOUT && VENDOR_DISPLAY && !(TEST_S2IDLE || TEST_DEEP)) {
		report_class("backlight", "actual_brightness");
	} else if (TIMEOUT) {
		const char *path = "/sys/class/backlight/ana6705/brightness";
		int ret = put(path, "400");

		msleep(VENDOR_DISPLAY ? 1500 : 300);
		if (VENDOR_DISPLAY)
			report_class("backlight", "actual_brightness");
		if (put(path, "640") || ret)
			put("/dev/kmsg", "CPH2201 ANA6705 backlight request failed\n");
		else if (VENDOR_DISPLAY) {
			put("/dev/kmsg", "CPH2201 ANA6705 brightness 400 and 640 submitted\n");
			msleep(100);
			report_class("backlight", "actual_brightness");
		} else
			put("/dev/kmsg", "CPH2201 ANA6705 DCS brightness 400 to 640 passed\n");
	}
	report_class("udc", "current_speed");
	report_class("udc", "state");
	report_class("leds", "max_brightness");
	report_class("leds", "brightness");
	report_driver("clk-mt6885-mfg");
	report_video_power(false);
	report_driver("panfrost");
	check_gpu();
	report_driver("spmi-mtk");
	report_rails();
	report_idle();
	check_cpufreq(0);
	check_cpufreq(4);
	report_class("thermal", "type");
	report_class("thermal", "cdev0_trip_point");
	report_driver("mt6360-regulator");
	report_driver("mt6360-adc");
	report_vbus();
	report_driver("mt6885-mt6359");
	report_driver("mtk-power-controller");
	report_driver("mtk-mmsys");
	report_driver("mtk-dvfsrc");
	report_driver("emi-icc-mt6885");
	report_driver("clk-mt6893-mm");
	report_driver("clk-mt6893-mdp");
	report_driver("mtk-smi-common");
	report_driver(VENDOR_DISPLAY ? "mtk-smi-larb-legacy" : "mtk-smi-larb");
	report_driver("clk-mt6893-aud");
	report_driver("mt8192-audio");
	report_class("sound", "id");
	report_pcm();
	check_mixer();
	report_class("rtc", "date");
	report_class("input", "name");
	report_class("power_supply", "capacity");
	report_power();
	report_class("thermal", "temp");
	report_class("block", "device/model");
	report_class("i2c-adapter", "name");
}

/* Report only the first press of each kind during a timed test. */
static void check_haptics(void)
{
	struct ff_effect effect = {
		.type = FF_RUMBLE,
		.id = -1,
		.u.rumble.strong_magnitude = 0xc000,
		.replay.length = 80,
	};
	struct input_event play = { .type = EV_FF, .value = 1 };
	char path[48], name[64];
	int fd;

	for (int i = 0; i < 16; i++) {
		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDWR | O_NONBLOCK);
		if (fd < 0)
			continue;
		if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) > 0 &&
		    !strcmp(name, "AW8697 haptics")) {
			if (!ioctl(fd, EVIOCSFF, &effect)) {
				play.code = effect.id;
				if (write(fd, &play, sizeof(play)) == sizeof(play)) {
					put("/dev/kmsg", "CPH2201 AW8697 80 ms rumble submitted\n");
					msleep(150);
				}
			}
			close(fd);
			return;
		}
		close(fd);
	}
}

/* A slow firmware response must not delay the return to LK. */
static void run_test(char *path)
{
	char *const args[] = { path, NULL };

	if (access(path, X_OK) || fork())
		return;
	execve(path, args, env);
	exit(1);
}

/* The test and the service need exclusive access to /dev/vcu in turn. */
static void start_vcu(void)
{
	char *const daemon[] = { "/vendor/bin/vpud", NULL };
	char *const test[] = { "/bin/test-vcu-dma", NULL };
	int status;
	pid_t pid;

	if (access(daemon[0], X_OK) || fork())
		return;
	pid = fork();
	if (!pid) {
		execve(test[0], test, env);
		_exit(127);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || status) {
		put("/dev/kmsg", "CPH2201 VCU DMA test failed, skipping service\n");
		_exit(1);
	}
	put("/dev/kmsg", "CPH2201 starting VCU service\n");
	execve(daemon[0], daemon, env);
	_exit(127);
}

static void check_input(void)
{
	static int fds[8], seen;
	static int opened;
	struct input_event ev;
	char path[32];

	for (int i = 0; i < 8; i++) {
		if (!opened) {
			snprintf(path, sizeof(path), "/dev/input/event%d", i);
			fds[i] = open(path, O_RDONLY | O_NONBLOCK);
		}
		if (fds[i] < 0)
			continue;
		for (int n = 0; n < 256 && read(fds[i], &ev, sizeof(ev)) == sizeof(ev); n++) {
			if (ev.type != EV_KEY || ev.value != 1)
				continue;
			if (ev.code == BTN_TOUCH && !(seen & 1)) {
				put("/dev/kmsg", "CPH2201 touch press received\n");
				put("/dev/tty1", "Touch detected.\n");
				seen |= 1;
			} else if (ev.code == KEY_VOLUMEUP && !(seen & 2)) {
				put("/dev/kmsg", "CPH2201 volume up received\n");
				put("/dev/tty1", "Volume up detected.\n");
				seen |= 2;
			} else if (ev.code == KEY_VOLUMEDOWN && !(seen & 4)) {
				put("/dev/kmsg", "CPH2201 volume down received\n");
				put("/dev/tty1", "Volume down detected.\n");
				seen |= 4;
			}
		}
	}
	opened = 1;
}

int main(void)
{
	struct utsname u;
	char product[120], line[160], cpus[32] = "?";
	int fd, status = -1, n, ret;
	int arch_ok;
	int arch = !access("/etc/arch-release", F_OK);
	pid_t pid;

	if (!arch)
		env[7] = "LD_LIBRARY_PATH=/system/lib64";
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	fd = open("/dev/kmsg", O_WRONLY);
	if (fd >= 0) {
		dup2(fd, 1);
		dup2(fd, 2);
	}
	uname(&u);
	fd = open("/sys/devices/system/cpu/online", O_RDONLY);
	if (fd >= 0) {
		n = read(fd, cpus, sizeof(cpus) - 1);
		if (n > 0)
			cpus[n - (cpus[n-1] == '\n')] = 0;
		close(fd);
	}
	snprintf(product, sizeof(product), "Linux %s CPUs %s", u.release, cpus);
	snprintf(line, sizeof(line), "CPH2201 initramfs PID 1: %s\n", product);
	put("/dev/kmsg", line);
	put("/dev/tty1", "\n\033[1;36mOPPO Reno5 Pro 5G   |   RAM console\033[0m\n");
	put("/dev/tty1", product);
	put("/dev/tty1", "\n");
	if (arch)
		put("/dev/tty1", "Arch Linux ARM on RAM disk\n");
	check_display();
	check_kms();
	pid = fork();
	if (!pid) {
		char *const args[] = {
			"bash", "--norc", "-c",
			arch ? ". /etc/os-release && [[ $ID == archarm ]] && "
			       "echo CPH2201 $PRETTY_NAME Bash $BASH_VERSION && "
			       "uname -a && dmesg >/dev/null" :
			       "uname -a && dmesg >/dev/null", NULL
		};

		execve("/bin/bash", args, env);
		return 127;
	}
	if (pid > 0)
		waitpid(pid, &status, 0);
	snprintf(line, sizeof(line), "CPH2201 Bash/uname/dmesg status %d\n", status);
	put("/dev/kmsg", line);
	arch_ok = arch && !status;
	if (!status)
		put("/dev/tty1", "\033[1;32mBash, uname and dmesg passed.\033[0m\n");
	if (TIMEOUT) {
		if (VENDOR_DISPLAY && (TEST_S2IDLE || TEST_DEEP))
			put("/dev/tty1",
			    "Suspend test | Two screen blanks, then a brightness test.\n");
		check_sleep();
		if (VENDOR_DISPLAY && (TEST_S2IDLE || TEST_DEEP)) {
			put("/dev/tty1", "Arch Linux ARM | Display wake test complete\n");
			check_kms();
		}
	}
	ret = gadget(product, status ? "CPH2201 PID1" : "CPH2201 Bash uname dmesg OK");
	chdir("/");
	if (!ret) {
		put("/dev/tty1", "USB serial ready. Open the ACM port on the host for Bash.\n");
		if (TIMEOUT)
			put("/dev/tty1", "Tap screen and press each volume key once.\n");
		pid = fork();
		if (!pid)
			return run_shell();
		for (int i = 0; pid > 0 && (!TIMEOUT || i < TIMEOUT * 10); i++) {
			if (TIMEOUT)
				check_input();
			if (TIMEOUT && (i == 85 || i == 270))
				run_test("/bin/sensors");
			if (TIMEOUT && i == 60)
				start_vcu();
			if (TIMEOUT && i == 150)
				run_test("/bin/test-jpeg");
			if (TIMEOUT && i == 130)
				run_test("/bin/test-bt");
			if (TIMEOUT && i == 10 && !access("/bin/test-wifi", X_OK)) {
				report_driver("mtk_conninfra");
				report_driver("wlan");
				report_class("net", "operstate");
				put("/dev/kmsg", "CPH2201 Wi-Fi testing three interface cycles\n");
			}
			/* Overlap the middle scan with Bluetooth controller startup. */
			if (TIMEOUT && (i == 10 || i == 125 || i == 260))
				run_test("/bin/test-wifi");
			if (i == 30)
				report_hardware();
			if (TIMEOUT && i == 100 && !access("/lib/firmware/aw8697_haptic_235.bin", R_OK))
				check_haptics();
			if (TIMEOUT && i == 310) {
				put("/dev/kmsg", "CPH2201 checking post-cleanup devices\n");
				if (VENDOR_DISPLAY && !(TEST_S2IDLE || TEST_DEEP))
					report_class("backlight", "actual_brightness");
				check_kms();
				if (VENDOR_DISPLAY)
					put("/dev/kmsg", "CPH2201 testing three video PM cycles\n");
				for (int n = 0; n < (VENDOR_DISPLAY ? 3 : 1); n++)
					report_video_power(true);
				if (VENDOR_DISPLAY && !(TEST_S2IDLE || TEST_DEEP)) {
					put("/dev/kmsg",
					    "CPH2201 checking display after video PM\n");
					check_kms();
					report_class("backlight", "actual_brightness");
				}
				check_gpu();
				report_rails();
				if (TEST_AUDIO) {
					check_capture();
					msleep(100);
					report_voltage("idle", "vaud18");
				}
				report_class("block", "device/model");
				report_power();
			}
			if (arch_ok && !(i % 50) && (TIMEOUT || i <= 350)) {
				put("/dev/tty1", "\033[1;36mArch Linux ARM\033[0m  |  USB Bash ready\n");
				put("/dev/tty1", product);
				put("/dev/tty1", "\n");
			}
			if (TIMEOUT && !(i % 50)) {
				snprintf(line, sizeof(line),
					 "Linux running. Returning to fastboot in %d seconds.\n",
					 TIMEOUT - i / 10);
				put("/dev/tty1", line);
			} else if (!TIMEOUT && i == 350) {
				put("/dev/tty1", "USB Bash ready. Type exit to return to fastboot.\n");
			}
			if (waitpid(-1, &status, WNOHANG) == pid) {
				if (status)
					sleep(10);
				break;
			}
			msleep(100);
		}
	} else {
		printf("CPH2201 USB setup failed, errno %d\n", errno);
		sleep(3);
		report_hardware();
		sleep(2);
	}
	puts("CPH2201 requesting LK bootloader");
	_sys_reboot(LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
		    LINUX_REBOOT_CMD_RESTART2, "bootloader");
	for (;;)
		sleep(10);
}
