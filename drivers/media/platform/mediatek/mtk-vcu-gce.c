// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 video command list inspection. No hardware commands are emitted. */
#define pr_fmt(fmt) "mtk-vcu-gce: " fmt

#include <linux/bitmap.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/xarray.h>

#include "mtk-vcu-gce.h"
#include "mtk-vcu-test.h"

static_assert(offsetof(struct mtk_vcu_gce_cmds, count) == 0xe800);
static_assert(sizeof(struct mtk_vcu_gce_cmds) == 0xe808);
static_assert(sizeof(struct mtk_vcu_gce_submit) == 32);
static_assert(sizeof(struct mtk_vcu_gce_wait) == 16);

/*
 * The daemon expects page-aligned readback addresses it can offset by a
 * word. Give it selectors into a bounded pool of ordinary, zeroed pages.
 * These pages have no DMA mapping and no physical address in the ABI.
 */
#define VCU_MAX_SCRATCH	256
static_assert(VCU_MAX_SCRATCH * PAGE_SIZE <= MTK_VCU_SCRATCH_END - MTK_VCU_SCRATCH_BASE);

struct vcu_scratch {
	struct file *owner;
	struct page *page;
	u64 tag;
	atomic_t mappings;
};

static DEFINE_MUTEX(scratch_lock);
static DEFINE_XARRAY_ALLOC(scratch_pages);
static u32 next_slot;
static u64 next_tag;

static void vcu_scratch_drop(unsigned long slot, struct vcu_scratch *buf)
{
	lockdep_assert_held(&scratch_lock);
	xa_erase(&scratch_pages, slot);
	__free_page(buf->page);
	kfree(buf);
}

void mtk_vcu_gce_release(struct file *file)
{
	struct vcu_scratch *buf;
	unsigned long slot;

	/* A mapping holds a file reference through the last VMA close. */
	guard(mutex)(&scratch_lock);
	xa_for_each(&scratch_pages, slot, buf)
		if (buf->owner == file)
			vcu_scratch_drop(slot, buf);
}

static int vcu_scratch_alloc(struct file *file, void __user *arg)
{
	struct mtk_vcu_memory mem = { .len = PAGE_SIZE };
	struct vcu_scratch *buf;
	u32 slot;
	int ret;

	buf = kzalloc_obj(*buf, GFP_KERNEL_ACCOUNT);
	if (!buf)
		return -ENOMEM;
	buf->page = alloc_page(GFP_KERNEL_ACCOUNT | __GFP_ZERO);
	if (!buf->page) {
		kfree(buf);
		return -ENOMEM;
	}
	{
		guard(mutex)(&scratch_lock);
		ret = xa_alloc_cyclic(&scratch_pages, &slot, buf, XA_LIMIT(0, VCU_MAX_SCRATCH - 1),
				      &next_slot, GFP_KERNEL_ACCOUNT);
		if (ret < 0) {
			__free_page(buf->page);
			kfree(buf);
			return ret == -EBUSY ? -ENOSPC : ret;
		}
		buf->tag = ++next_tag;
	}
	mem.tag = buf->tag;
	mem.pa = MTK_VCU_SCRATCH_BASE + slot * PAGE_SIZE;
	ret = copy_to_user(arg, &mem, sizeof(mem));

	/* Publish only after returning the handle, without faulting under the lock. */
	guard(mutex)(&scratch_lock);
	if (ret) {
		vcu_scratch_drop(slot, buf);
		return -EFAULT;
	}
	buf->owner = file;
	return 0;
}

static struct vcu_scratch *vcu_scratch_word(struct file *file, u64 addr)
{
	struct vcu_scratch *buf;

	lockdep_assert_held(&scratch_lock);
	if (!IS_ALIGNED(addr, sizeof(u32)) || addr < MTK_VCU_SCRATCH_BASE ||
	    addr >= MTK_VCU_SCRATCH_END)
		return NULL;
	buf = xa_load(&scratch_pages, (addr - MTK_VCU_SCRATCH_BASE) >> PAGE_SHIFT);
	return buf && buf->owner == file ? buf : NULL;
}

static int vcu_scratch_free(struct file *file, void __user *arg)
{
	struct mtk_vcu_memory mem;
	struct vcu_scratch *buf;

	if (copy_from_user(&mem, arg, sizeof(mem)))
		return -EFAULT;
	if (!IS_ALIGNED(mem.pa, PAGE_SIZE))
		return -EINVAL;
	{
		guard(mutex)(&scratch_lock);
		buf = vcu_scratch_word(file, mem.pa);
		if (!buf || buf->tag != mem.tag)
			return -ENOENT;
		if (atomic_read(&buf->mappings))
			return -EBUSY;
		vcu_scratch_drop((mem.pa - MTK_VCU_SCRATCH_BASE) >> PAGE_SHIFT, buf);
	}
	return clear_user(arg, sizeof(mem)) ? -EFAULT : 0;
}

static void vcu_scratch_open(struct vm_area_struct *vma)
{
	struct vcu_scratch *buf = vma->vm_private_data;

	atomic_inc(&buf->mappings);
}

static void vcu_scratch_close(struct vm_area_struct *vma)
{
	struct vcu_scratch *buf = vma->vm_private_data;

	atomic_dec(&buf->mappings);
}

static const struct vm_operations_struct vcu_scratch_ops = {
	.open = vcu_scratch_open,
	.close = vcu_scratch_close,
};

int mtk_vcu_gce_mmap(struct file *file, struct vm_area_struct *vma)
{
	unsigned long offset = vma->vm_pgoff;
	struct vcu_scratch *buf;
	int ret;

	if (vma->vm_end - vma->vm_start != PAGE_SIZE)
		return -EINVAL;
	if (offset >= MTK_VCU_PA_BASE >> PAGE_SHIFT)
		offset -= MTK_VCU_PA_BASE >> PAGE_SHIFT;
	if (offset >= MTK_VCU_SCRATCH_END >> PAGE_SHIFT)
		return -EINVAL;

	guard(mutex)(&scratch_lock);
	buf = vcu_scratch_word(file, (u64)offset << PAGE_SHIFT);
	if (!buf)
		return -ENOENT;
	ret = vm_insert_page(vma, vma->vm_start, buf->page);
	if (ret)
		return ret;
	vma->vm_private_data = buf;
	vma->vm_ops = &vcu_scratch_ops;
	vcu_scratch_open(vma);
	return 0;
}

/* Firmware ABI values. VDEC uses one queue for both LAT and CORE. */
enum vcu_codec {
	VCU_VDEC,
	VCU_VENC,
};

/* Register numbers in the daemon ABI, never mapped as MMIO here. */
#define VCU_DEC_BASE		0x16000000
#define VCU_DEC_SIZE		0x29000
#define VCU_ENC_BASE(core)	(0x17020000 + (core) * 0x800000)
#define VCU_ENC_SIZE		0x2000

static bool vcu_register_valid(u32 codec, u64 offset)
{
	if (!IS_ALIGNED(offset, sizeof(u32)))
		return false;
	if (codec == VCU_VENC)
		return offset < VCU_ENC_SIZE;

	/*
	 * The service uses more of the decoder aperture than the VLD and
	 * MISC status registers described by the platform resources. Include
	 * the LAT and CORE codec banks seen in the CPH2201 frame setup, but
	 * keep the unused gap, SMI arbiters and clock controllers out.
	 */
	return offset < 0x1000 ||
	       (offset >= 0x4000 && offset < 0x5000) ||
	       (offset >= 0x10000 && offset < 0x14000) ||
	       (offset >= 0x15000 && offset < 0x17000) ||
	       (offset >= 0x20000 && offset < VCU_DEC_SIZE);
}

static bool vcu_event_valid(u32 codec, u64 event)
{
	if (codec == VCU_VENC)
		return event == 32 || event == 36 || event == 37 || event == 38;
	/* Each decoder stage reserves events 12 through 14. */
	return event < 32 && (event % 16 < 12 || event % 16 == 15);
}

static int vcu_inspect_cmd(struct file *file, u32 codec, u8 opcode, bool reg, u64 addr, u64 data)
{
	switch (opcode) {
	case VCU_READ:
		return reg ? 0 : -EINVAL;
	case VCU_WRITE:
	case VCU_POLL_REG:
		return reg && data <= U32_MAX ? 0 : -EINVAL;
	case VCU_WAIT_EVENT:
		return vcu_event_valid(codec, data) ? 0 : -EINVAL;
	case VCU_MEM_MOVE:
		if (!vcu_scratch_word(file, data))
			return -ENOENT;
		break;
	case VCU_POLL_ADDR:
		if (data > U32_MAX)
			return -EINVAL;
		break;
	case VCU_SEC_WRITE:
		return -EACCES;
	default:
		return -EINVAL;
	}
	return reg || vcu_scratch_word(file, addr) ? 0 : -EINVAL;
}

static int vcu_inspect_list(struct file *file, const struct mtk_vcu_gce_submit *req,
			    const struct mtk_vcu_gce_cmds *cmds)
{
	unsigned int nbits = (req->codec == VCU_VENC ? VCU_ENC_SIZE : VCU_DEC_SIZE) / sizeof(u32);
	u32 base = req->codec == VCU_VENC ? VCU_ENC_BASE(req->core) : VCU_DEC_BASE;
	unsigned int count[VCU_SEC_WRITE] = {};
	char offsets[128] = {};
	unsigned int i, pos = 0;
	int ret;

	unsigned long *registers __free(bitmap) = bitmap_zalloc(nbits, GFP_KERNEL_ACCOUNT);

	if (!registers)
		return -ENOMEM;
	{
		guard(mutex)(&scratch_lock);
		for (i = 0; i < cmds->count; i++) {
			u64 offset = cmds->addr[i] - base;
			bool reg = vcu_register_valid(req->codec, offset);
			u8 op = cmds->cmd[i];

			ret = vcu_inspect_cmd(file, req->codec, op, reg, cmds->addr[i],
					      cmds->data[i]);
			if (ret) {
				pr_info_ratelimited("codec %u core %u rejected %u/%u op %u (%d)\n",
						    req->codec, req->core, i, cmds->count, op, ret);
				return ret;
			}
			count[op]++;
			if (reg && op != VCU_WAIT_EVENT)
				__set_bit(offset / sizeof(u32), registers);
		}
	}

	/* Keep only counts and a bounded sample of relative register offsets. */
	for_each_set_bit(i, registers, nbits) {
		if (sizeof(offsets) - pos < 7)
			break;
		pos += scnprintf(offsets + pos, sizeof(offsets) - pos, " %x", i * 4);
	}
	pr_info_ratelimited("codec %u core %u cmds %u read %u write %u poll %u wait %u move %u polladdr %u regs %u:%s (execution disabled)\n",
			    req->codec, req->core, cmds->count, count[VCU_READ], count[VCU_WRITE],
			    count[VCU_POLL_REG], count[VCU_WAIT_EVENT], count[VCU_MEM_MOVE],
			    count[VCU_POLL_ADDR], bitmap_weight(registers, nbits), offsets);

	if (IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_TEST) && req->codec == VCU_VENC && !req->core)
		mtk_vcu_test_check_job(cmds);

	/* A valid register offset says nothing about the DMA addresses in writes. */
	return -EOPNOTSUPP;
}

static int vcu_inspect_submit(struct file *file, void __user *arg)
{
	struct mtk_vcu_gce_submit req;
	struct mtk_vcu_gce_cmds *cmds __free(kvfree) = NULL;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.secure)
		return -EACCES;
	if (req.codec > VCU_VENC || req.core > 1 || (req.codec == VCU_VDEC && req.core))
		return -EINVAL;
	cmds = vmemdup_user(u64_to_user_ptr(req.commands), sizeof(*cmds));
	if (IS_ERR(cmds))
		return PTR_ERR(cmds);
	if (!cmds->count || cmds->count > MTK_VCU_GCE_MAX_CMDS)
		return -EINVAL;
	return vcu_inspect_list(file, &req, cmds);
}

int mtk_vcu_gce_ioctl(struct file *file, unsigned int cmd, void __user *arg)
{
	switch (cmd) {
	case MTK_VCU_PA_ALLOC:
		return vcu_scratch_alloc(file, arg);
	case MTK_VCU_PA_FREE:
		return vcu_scratch_free(file, arg);
	case MTK_VCU_GCE_FLUSH:
		return vcu_inspect_submit(file, arg);
	case MTK_VCU_GCE_WAIT:
		return -EOPNOTSUPP;
	default:
		return -ENOTTY;
	}
}
