// SPDX-License-Identifier: GPL-2.0-only
/* Exercise both VENC0 JPEG engines with two opposite luminance patterns. */
#include <nolibc.h>
#include <linux/videodev2.h>
#include <poll.h>

#define WIDTH 128
#define HEIGHT 128
#define PIXELS (WIDTH * HEIGHT)
#define BS_SIZE (PIXELS * 4)
#define OUTPUT V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
#define CAPTURE V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE

struct queue {
	struct v4l2_buffer buffer;
	struct v4l2_plane planes[VIDEO_MAX_PLANES];
	uint8_t *data[VIDEO_MAX_PLANES];
};

static uint8_t bitstream[BS_SIZE];
static const char *engine;

static void fail(const char *what, int err)
{
	char msg[120];

	snprintf(msg, sizeof(msg), "CPH2201 JPEG %s %s failed errno %d\n", engine, what, err);
	write(1, msg, strlen(msg));
	exit(1);
}

static void command(int fd, unsigned long cmd, void *arg, const char *what)
{
	if (ioctl(fd, cmd, arg) < 0)
		fail(what, errno);
}

static int open_codec(const char *name)
{
	struct v4l2_capability cap;
	char path[64], buf[32];
	int i, fd, n;

	for (i = 0; i < VIDEO_MAX_FRAME; i++) {
		snprintf(path, sizeof(path), "/sys/class/video4linux/video%d/name", i);
		fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		n = read(fd, buf, sizeof(buf));
		close(fd);
		if (n != strlen(name) + 1 || memcmp(buf, name, n - 1))
			continue;
		snprintf(path, sizeof(path), "/dev/video%d", i);
		fd = open(path, O_RDWR | O_NONBLOCK);
		if (fd < 0)
			fail("open", errno);
		command(fd, VIDIOC_QUERYCAP, &cap, "querycap");
		if (strcmp((char *)cap.driver, name) ||
		    !(cap.device_caps & V4L2_CAP_VIDEO_M2M_MPLANE) ||
		    !(cap.device_caps & V4L2_CAP_STREAMING))
			fail("capabilities", EPROTO);
		return fd;
	}
	fail("device", ENODEV);
	return -1;
}

static void queue_format(int fd, unsigned int type, unsigned int fourcc, unsigned int planes)
{
	struct v4l2_format fmt = { .type = type };
	struct v4l2_pix_format_mplane *pix = &fmt.fmt.pix_mp;

	/* The decoder derives the capture format from the first JPEG header. */
	if (fourcc == V4L2_PIX_FMT_YUV420M) {
		command(fd, VIDIOC_G_FMT, &fmt, "decoded format");
	} else {
		pix->width = WIDTH;
		pix->height = HEIGHT;
		pix->pixelformat = fourcc;
		pix->field = V4L2_FIELD_NONE;
		if (fourcc == V4L2_PIX_FMT_JPEG)
			pix->plane_fmt[0].sizeimage = BS_SIZE;
		command(fd, VIDIOC_S_FMT, &fmt, "set format");
	}
	if (pix->width != WIDTH || pix->height != HEIGHT ||
	    pix->pixelformat != fourcc || pix->num_planes != planes ||
	    (planes > 1 && pix->plane_fmt[0].bytesperline != WIDTH))
		fail("format", EPROTO);
}

static void allocate(int fd, struct queue *q, unsigned int type, unsigned int planes)
{
	struct v4l2_requestbuffers req = {
		.count = 1, .type = type, .memory = V4L2_MEMORY_MMAP,
	};
	unsigned int i;

	command(fd, VIDIOC_REQBUFS, &req, "allocate");
	q->buffer.type = type;
	q->buffer.memory = V4L2_MEMORY_MMAP;
	q->buffer.m.planes = q->planes;
	q->buffer.length = planes;
	command(fd, VIDIOC_QUERYBUF, &q->buffer, "query buffer");
	if (q->buffer.length != planes)
		fail("plane count", EPROTO);
	for (i = 0; i < planes; i++) {
		struct v4l2_plane *p = &q->planes[i];
		unsigned int min_size = i ? PIXELS / (planes == 2 ? 2 : 4) : PIXELS;

		if (p->length < (planes == 1 ? BS_SIZE : min_size))
			fail("buffer length", ENOSPC);
		q->data[i] = mmap(NULL, p->length, PROT_READ | PROT_WRITE,
				  MAP_SHARED, fd, p->m.mem_offset);
		if (q->data[i] == MAP_FAILED)
			fail("mmap", errno);
	}
}

static void start(int fd, struct queue *q)
{
	command(fd, VIDIOC_QBUF, &q->buffer, "queue");
	command(fd, VIDIOC_STREAMON, &q->buffer.type, "stream on");
}

static void stop(int fd, struct queue *q)
{
	unsigned int i;

	command(fd, VIDIOC_STREAMOFF, &q->buffer.type, "stream off");
	for (i = 0; i < q->buffer.length; i++)
		munmap(q->data[i], q->planes[i].length);
}

static void finish(int fd, struct queue *src, struct queue *dst)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };
	int ret = poll(&p, 1, 2000);

	if (ret <= 0)
		fail("completion", ret ? errno : ETIMEDOUT);
	command(fd, VIDIOC_DQBUF, &dst->buffer, "capture dequeue");
	command(fd, VIDIOC_DQBUF, &src->buffer, "output dequeue");
	if ((src->buffer.flags | dst->buffer.flags) & V4L2_BUF_FLAG_ERROR)
		fail("frame", EIO);
}

static unsigned int encode(int top, int bottom)
{
	struct queue src = {}, dst = {};
	unsigned int len;
	int fd;

	engine = "encoder";
	fd = open_codec("mtk-jpeg-enc");
	queue_format(fd, OUTPUT, V4L2_PIX_FMT_NV12M, 2);
	queue_format(fd, CAPTURE, V4L2_PIX_FMT_JPEG, 1);
	allocate(fd, &src, OUTPUT, 2);
	allocate(fd, &dst, CAPTURE, 1);
	memset(src.data[0], top, PIXELS / 2);
	memset(src.data[0] + PIXELS / 2, bottom, PIXELS / 2);
	memset(src.data[1], 128, PIXELS / 2);
	src.planes[0].bytesused = PIXELS;
	src.planes[1].bytesused = PIXELS / 2;
	start(fd, &src);
	start(fd, &dst);
	finish(fd, &src, &dst);
	len = dst.planes[0].bytesused;
	if (len < 4 || len > BS_SIZE || dst.data[0][0] != 0xff || dst.data[0][1] != 0xd8)
		fail("JPEG header", EBADMSG);
	memcpy(bitstream, dst.data[0], len);
	while (len >= 4 && (bitstream[len - 2] != 0xff || bitstream[len - 1] != 0xd9))
		len--;
	if (len < 4)
		fail("JPEG end marker", EBADMSG);
	stop(fd, &dst);
	stop(fd, &src);
	close(fd);
	return len;
}

static int average(const uint8_t *start)
{
	unsigned int sum = 0, i;

	for (i = 0; i < PIXELS / 2; i++)
		sum += start[i];
	return sum / (PIXELS / 2);
}

static void round_trip(int top, int bottom)
{
	struct queue src = {}, dst = {};
	unsigned int len = encode(top, bottom);
	char msg[120];
	int fd, a, b;

	snprintf(msg, sizeof(msg), "CPH2201 JPEG encoder complete %u bytes\n", len);
	write(1, msg, strlen(msg));
	engine = "decoder";
	fd = open_codec("mtk-jpeg-dec");
	queue_format(fd, OUTPUT, V4L2_PIX_FMT_JPEG, 1);
	allocate(fd, &src, OUTPUT, 1);
	memcpy(src.data[0], bitstream, len);
	src.planes[0].bytesused = len;
	start(fd, &src);
	queue_format(fd, CAPTURE, V4L2_PIX_FMT_YUV420M, 3);
	allocate(fd, &dst, CAPTURE, 3);
	start(fd, &dst);
	finish(fd, &src, &dst);
	if (dst.planes[0].bytesused < PIXELS)
		fail("short frame", EIO);
	a = average(dst.data[0]);
	b = average(dst.data[0] + PIXELS / 2);
	stop(fd, &dst);
	stop(fd, &src);
	close(fd);
	if (a < top - 8 || a > top + 8 || b < bottom - 8 || b > bottom + 8)
		fail("luma", EBADMSG);
	snprintf(msg, sizeof(msg),
		 "CPH2201 JPEG hardware round-trip 128x128 encoded %u bytes luma %d %d\n",
		 len, a, b);
	write(1, msg, strlen(msg));
}

int main(void)
{
	round_trip(48, 208);
	round_trip(208, 48);
	return 0;
}
