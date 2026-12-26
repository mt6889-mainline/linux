// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6885 userspace video codec communication service.
 *
 * The original MT6885 VCU ABI is implemented by an ARM daemon. It has two
 * receiver threads, one for each codec direction, and a shared data area.
 * Only format discovery is supported here. No MMIO, physical addresses,
 * command queues or arbitrary DMA mappings are delegated to the daemon.
 */
#define pr_fmt(fmt) "mtk-vcu: " fmt

#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pid.h>
#include <linux/sched/signal.h>
#include <linux/uaccess.h>
#include <linux/videodev2.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>
#include <media/mediatek/mtk-vcu.h>
#include <uapi/linux/mtk-vcu.h>

#define VCU_INIT		0
#define VCU_DEC_COMMON		1
#define VCU_ENC_COMMON		14
#define VCU_IPI_MAX		50
#define VCU_DEC_QUERY		0xa006
#define VCU_DEC_QUERY_ACK	0xb006
#define VCU_ENC_QUERY		0xc004
#define VCU_ENC_QUERY_ACK	0xd004
#define VCU_DEC_GET_FORMATS	8
#define VCU_ENC_GET_FORMATS	0

struct vcu_init {
	u32 running;
	u8 version[16];
	u32 dec_caps;
	u32 enc_caps;
};

/* The service echoes these two tokens unchanged. Never pass pointers. */
struct vcu_query {
	u32 cmd;
	u32 param;
	u64 instance;
	u64 token;
};

struct vcu_ack {
	u32 cmd;
	s32 status;
	u64 instance;
	u32 param;
	u32 reserved;
	u64 token;
	u32 address;
	u32 padding;
};

static_assert(sizeof(struct mtk_vcu_message) == 88);
static_assert(sizeof(struct mtk_vcu_format) == 12);
static_assert(sizeof(struct vcu_query) == 24);
static_assert(sizeof(struct vcu_ack) == 40);

struct vcu_channel {
	struct mtk_vcu_format formats[MTK_VCU_MAX_DEC_FORMATS];
	unsigned int count;
	bool pending;
	bool dispatched;
};

struct vcu_session {
	struct pid *owner;
	unsigned int opens;
	void *shmem;
	unsigned long base;
	unsigned long size;
	bool running;
	bool stopped;
	u32 generation;
	struct vcu_channel channels[2];
};

/* All descriptors and mappings of the daemon belong to one session. */
static struct vcu_session vcu;
static DEFINE_MUTEX(vcu_lock);
static DECLARE_WAIT_QUEUE_HEAD(vcu_wait);

/**
 * mtk_vcu_get_formats() - snapshot a validated codec format table
 * @encoder: true for encoding, false for decoding
 * @formats: caller-provided array
 * @capacity: number of array entries
 *
 * Return: table length, -ENODEV if offline, -EAGAIN during discovery,
 * -ENOSPC for a short array or -EINVAL for an invalid destination.
 */
int mtk_vcu_get_formats(bool encoder, struct mtk_vcu_format *formats, unsigned int capacity)
{
	const struct vcu_channel *chan = &vcu.channels[encoder];

	if (!formats)
		return -EINVAL;

	guard(mutex)(&vcu_lock);
	if (!vcu.running)
		return -ENODEV;
	if (!chan->count)
		return -EAGAIN;
	if (chan->count > capacity)
		return -ENOSPC;
	memcpy(formats, chan->formats, chan->count * sizeof(*formats));
	return chan->count;
}
EXPORT_SYMBOL_GPL(mtk_vcu_get_formats);

static int vcu_init_service(const struct mtk_vcu_message *msg)
{
	struct vcu_init init;

	if (msg->len < sizeof(init))
		return -EINVAL;
	memcpy(&init, msg->data, sizeof(init));
	if (init.running > 1)
		return -EINVAL;

	guard(mutex)(&vcu_lock);
	if (init.running && vcu.running)
		return -EALREADY;
	vcu.generation++;
	memset(vcu.channels, 0, sizeof(vcu.channels));
	vcu.running = init.running;
	WRITE_ONCE(vcu.stopped, !init.running);
	WRITE_ONCE(vcu.channels[0].pending, vcu.running);
	WRITE_ONCE(vcu.channels[1].pending, vcu.running);
	wake_up_all(&vcu_wait);
	pr_info("daemon %s\n", vcu.running ? "online" : "offline");
	return 0;
}

static int vcu_get_message(struct mtk_vcu_message __user *out)
{
	struct mtk_vcu_message msg = {};
	struct vcu_query query;
	struct vcu_channel *chan;
	bool encoder;
	s32 id;
	int ret;

	if (get_user(id, &out->id))
		return -EFAULT;
	if (id < 0 || id >= VCU_IPI_MAX)
		return -EINVAL;
	encoder = id >= VCU_ENC_COMMON;
	chan = &vcu.channels[encoder];
	ret = wait_event_freezable(vcu_wait, READ_ONCE(chan->pending) || READ_ONCE(vcu.stopped));
	if (ret)
		return ret;

	{
		guard(mutex)(&vcu_lock);
		if (!vcu.running)
			return -ESHUTDOWN;
		if (!chan->pending)
			return -EAGAIN;
		msg.id = encoder ? VCU_ENC_COMMON : VCU_DEC_COMMON;
		msg.len = sizeof(query);
		query.cmd = encoder ? VCU_ENC_QUERY : VCU_DEC_QUERY;
		query.param = encoder ? VCU_ENC_GET_FORMATS : VCU_DEC_GET_FORMATS;
		query.instance = msg.id;
		query.token = vcu.generation;
		memcpy(msg.data, &query, sizeof(query));
		WRITE_ONCE(chan->pending, false);
		chan->dispatched = true;
	}

	if (copy_to_user(out, &msg, sizeof(msg))) {
		guard(mutex)(&vcu_lock);
		if (query.token == vcu.generation && chan->dispatched) {
			chan->dispatched = false;
			WRITE_ONCE(chan->pending, true);
			wake_up_all(&vcu_wait);
		}
		return -EFAULT;
	}
	return 0;
}

static int vcu_format_ack(const struct mtk_vcu_message *msg)
{
	bool encoder = msg->id == VCU_ENC_COMMON;
	struct vcu_channel *chan = &vcu.channels[encoder];
	unsigned int limit = encoder ? MTK_VCU_MAX_ENC_FORMATS : MTK_VCU_MAX_DEC_FORMATS;
	size_t bytes = limit * sizeof(*chan->formats);
	unsigned long offset;
	struct vcu_ack ack;
	unsigned int i;
	bool h264 = false;

	if (msg->id != VCU_ENC_COMMON && msg->id != VCU_DEC_COMMON)
		return -EOPNOTSUPP;
	if (msg->len < offsetofend(struct vcu_ack, address))
		return -EINVAL;
	memcpy(&ack, msg->data, sizeof(ack));
	if (ack.cmd != (encoder ? VCU_ENC_QUERY_ACK : VCU_DEC_QUERY_ACK) ||
	    ack.param != (encoder ? VCU_ENC_GET_FORMATS : VCU_DEC_GET_FORMATS) ||
	    ack.instance != msg->id)
		return -EPROTO;

	guard(mutex)(&vcu_lock);
	if (!vcu.running || !chan->dispatched || ack.token != vcu.generation)
		return -ESTALE;
	if (ack.status)
		return -EIO;

	/* Only the relocated DMEM area can supply capability tables. */
	if (!vcu.base || ack.address < vcu.base || bytes > vcu.size)
		return -ERANGE;
	offset = ack.address - vcu.base;
	if (offset > vcu.size - bytes)
		return -ERANGE;

	/* Validate a private snapshot, never the writable shared mapping. */
	memcpy(chan->formats, vcu.shmem + offset, bytes);
	for (i = 0; i < limit && chan->formats[i].fourcc; i++) {
		const struct mtk_vcu_format *fmt = &chan->formats[i];

		if ((fmt->type != MTK_VCU_FMT_FRAME && fmt->type != encoder) ||
		    !fmt->num_planes || fmt->num_planes > VIDEO_MAX_PLANES)
			return -EPROTO;
		if (fmt->type == encoder && fmt->fourcc == V4L2_PIX_FMT_H264)
			h264 = true;
	}
	if (!i)
		return -ENODATA;
	chan->count = i;
	chan->dispatched = false;
	pr_info("%s formats %u H264 %d\n", encoder ? "encoder" : "decoder", i, h264);
	return 0;
}

static long vcu_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct mtk_vcu_message __user *ptr = (void __user *)arg;
	struct mtk_vcu_message msg;
	int ret;

	if (task_tgid(current) != vcu.owner)
		return -EPERM;
	switch (cmd) {
	case MTK_VCU_GET_OBJECT:
		return vcu_get_message(ptr);
	case MTK_VCU_SET_OBJECT:
		if (copy_from_user(&msg, ptr, sizeof(msg)))
			return -EFAULT;
		if (msg.len > sizeof(msg.data))
			return -EMSGSIZE;
		ret = msg.id == VCU_INIT ? vcu_init_service(&msg) : vcu_format_ack(&msg);
		if (ret)
			pr_warn_ratelimited("IPI %d length %u rejected: %d\n", msg.id, msg.len, ret);
		return ret;
	case MTK_VCU_GET_LOG_OBJECT:
		/* This service has no logging requests for the daemon. */
		ret = wait_event_freezable(vcu_wait, READ_ONCE(vcu.stopped));
		return ret ?: -ESHUTDOWN;
	default:
		pr_warn_ratelimited("unsupported ioctl %#x\n", cmd);
		return -ENOTTY;
	}
}

static int vcu_mmap(struct file *file, struct vm_area_struct *vma)
{
	unsigned long len = vma->vm_end - vma->vm_start;
	int ret;

	if (task_tgid(current) != vcu.owner)
		return -EPERM;
	if (!(vma->vm_flags & VM_SHARED) || vma->vm_flags & VM_EXEC)
		return -EINVAL;
	if (len > MTK_VCU_SHMEM_SIZE ||
	    (vma->vm_pgoff != MTK_VCU_SHMEM_ALLOC >> PAGE_SHIFT &&
	     vma->vm_pgoff != MTK_VCU_SHMEM_COMMIT >> PAGE_SHIFT)) {
		pr_warn_ratelimited("unsupported mmap offset %#lx length %lu\n",
				    vma->vm_pgoff, len);
		return -EINVAL;
	}
	vm_flags_clear(vma, VM_MAYEXEC);
	vm_flags_set(vma, VM_DONTCOPY | VM_DONTDUMP | VM_DONTEXPAND);
	ret = remap_vmalloc_range(vma, vcu.shmem, 0);
	if (!ret && vma->vm_pgoff == MTK_VCU_SHMEM_COMMIT >> PAGE_SHIFT) {
		guard(mutex)(&vcu_lock);
		vcu.base = vma->vm_start;
		vcu.size = len;
	}
	return ret;
}

static int vcu_open(struct inode *inode, struct file *file)
{
	guard(mutex)(&vcu_lock);
	if (!vcu.opens) {
		vcu.shmem = vmalloc_user(MTK_VCU_SHMEM_SIZE);
		if (!vcu.shmem)
			return -ENOMEM;
		vcu.owner = get_pid(task_tgid(current));
	} else if (vcu.owner != task_tgid(current)) {
		return -EBUSY;
	}
	vcu.opens++;
	return stream_open(inode, file);
}

static int vcu_release(struct inode *inode, struct file *file)
{
	guard(mutex)(&vcu_lock);
	if (!--vcu.opens) {
		put_pid(vcu.owner);
		vfree(vcu.shmem);
		memset(&vcu, 0, sizeof(vcu));
	}
	return 0;
}

static const struct file_operations vcu_fops = {
	.owner = THIS_MODULE,
	.open = vcu_open,
	.release = vcu_release,
	.mmap = vcu_mmap,
	.unlocked_ioctl = vcu_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static struct miscdevice vcu_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "vcu",
	.fops = &vcu_fops,
	.mode = 0600,
};
module_misc_device(vcu_device);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MediaTek MT6885 video codec daemon transport");
