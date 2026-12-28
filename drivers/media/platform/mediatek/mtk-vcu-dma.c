// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 video work buffers. Both codec pipelines share the second 4 GiB IOVA window. */
#define pr_fmt(fmt) "mtk-vcu-dma: " fmt

#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/iommu.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <uapi/linux/mtk-vcu.h>

#include "mt6885-venc.h"
#include "mtk-vcu-dma.h"

#define VCU_MAX_BUFFERS		512
#define VCU_MAX_TOTAL_SIZE	SZ_128M

static_assert(sizeof(struct mtk_vcu_memory) == 32);

struct vcu_buffer {
	struct list_head list;
	struct file *owner;
	struct device *dev;
	dma_addr_t dma;
	void *cpu;
	u32 len;
	u64 tag;
	atomic_t mappings;
};

/* MT6885 has one codec subsystem and one daemon for all four engines. */
static DEFINE_MUTEX(pool_lock);
static LIST_HEAD(buffers);
static size_t total_bytes;
static unsigned int num_buffers;
static u64 next_tag;
static struct device *engines[4];

static struct device *vcu_dma_device(void)
{
	unsigned int i;

	lockdep_assert_held(&pool_lock);
	for (i = 0; i < ARRAY_SIZE(engines); i++)
		if (engines[i])
			return engines[i];
	return NULL;
}

static void vcu_unmap_buffer(struct vcu_buffer *buf)
{
	lockdep_assert_held(&pool_lock);
	if (buf->dev) {
		dma_free_coherent(buf->dev, PAGE_ALIGN(buf->len), buf->cpu, buf->dma);
		buf->dev = NULL;
	}
}

static void vcu_drop_buffer(struct vcu_buffer *buf)
{
	vcu_unmap_buffer(buf);
	list_del(&buf->list);
	num_buffers--;
	total_bytes -= PAGE_ALIGN(buf->len);
	kfree(buf);
}

void mtk_vcu_dma_release(struct file *file)
{
	struct vcu_buffer *buf, *next;

	/* All VMAs hold a file reference, so none can remain at release. */
	guard(mutex)(&pool_lock);
	list_for_each_entry_safe(buf, next, &buffers, list)
		if (buf->owner == file)
			vcu_drop_buffer(buf);
}

static int vcu_alloc_buffer(struct file *file, struct mtk_vcu_memory *mem)
{
	size_t size = PAGE_ALIGN(mem->len);
	struct vcu_buffer *buf;
	struct device *dev;

	if (!mem->len || mem->len > VCU_MAX_TOTAL_SIZE)
		return -EINVAL;
	guard(mutex)(&pool_lock);
	dev = vcu_dma_device();
	if (!dev)
		return -ENODEV;
	if (num_buffers >= VCU_MAX_BUFFERS || size > VCU_MAX_TOTAL_SIZE - total_bytes)
		return -ENOSPC;
	buf = kzalloc_obj(*buf);
	if (!buf)
		return -ENOMEM;
	buf->cpu = dma_alloc_coherent(dev, size, &buf->dma, GFP_KERNEL | __GFP_ACCOUNT);
	if (!buf->cpu) {
		kfree(buf);
		return -ENOMEM;
	}
	buf->dev = dev;
	buf->len = mem->len;
	if (upper_32_bits(buf->dma) != 1 || upper_32_bits(buf->dma + size - 1) != 1) {
		vcu_unmap_buffer(buf);
		kfree(buf);
		return -ERANGE;
	}
	buf->tag = ++next_tag;
	buf->owner = file;
	list_add(&buf->list, &buffers);
	total_bytes += size;
	num_buffers++;
	/* SMI supplies bit 32. The ARM32 interface receives the low word. */
	*mem = (struct mtk_vcu_memory) {
		.iova = lower_32_bits(buf->dma),
		.len = buf->len,
		.tag = buf->tag,
	};
	return 0;
}

static int vcu_free_buffer(struct file *file, struct mtk_vcu_memory *mem)
{
	struct vcu_buffer *buf;

	guard(mutex)(&pool_lock);
	list_for_each_entry(buf, &buffers, list) {
		if (file != buf->owner || mem->tag != buf->tag ||
		    mem->len != buf->len || mem->iova != lower_32_bits(buf->dma))
			continue;
		if (atomic_read(&buf->mappings))
			return -EBUSY;
		vcu_drop_buffer(buf);
		mem->tag = 0;
		mem->iova = 0;
		mem->pa = 0;
		return 0;
	}
	return -ENOENT;
}

static struct vcu_buffer *vcu_find_buffer(struct file *file, u64 offset, size_t len)
{
	struct vcu_buffer *buf;

	lockdep_assert_held(&pool_lock);
	if (!len || offset > DMA_BIT_MASK(33))
		return NULL;
	offset |= SZ_4G;
	list_for_each_entry(buf, &buffers, list) {
		size_t size = PAGE_ALIGN(buf->len);

		if (file == buf->owner && buf->dev && len <= size &&
		    offset >= buf->dma && offset - buf->dma <= size - len)
			return buf;
	}
	return NULL;
}

/* Never retain a CPU pointer across a daemon transaction. */
int mtk_vcu_dma_check(struct file *file, const struct mtk_vcu_memory *mem,
		      void *prefix, size_t len)
{
	struct vcu_buffer *buf;

	if (mem->iova > U32_MAX || len > mem->len)
		return -EINVAL;
	guard(mutex)(&pool_lock);
	buf = vcu_find_buffer(file, mem->iova, mem->len);
	if (!buf || buf->tag != mem->tag || buf->len != mem->len ||
	    lower_32_bits(buf->dma) != mem->iova)
		return -ENOENT;
	if (len) {
		dma_rmb();
		memcpy(prefix, buf->cpu, len);
	}
	return 0;
}

static int vcu_sync_buffer(struct file *file, unsigned int cmd, struct mtk_vcu_memory *mem)
{
	guard(mutex)(&pool_lock);
	if (cmd != MTK_VCU_CACHE_FLUSH_ALL && !vcu_find_buffer(file, mem->iova, mem->len))
		return -ENOENT;

	/* Both legacy mmap aliases use the same coherent DMA allocation. */
	if (cmd == MTK_VCU_CACHE_INVALIDATE)
		dma_rmb();
	else
		dma_wmb();
	return 0;
}

int mtk_vcu_dma_ioctl(struct file *file, unsigned int cmd, void __user *arg)
{
	struct mtk_vcu_memory mem;
	int ret;

	if (cmd != MTK_VCU_CACHE_FLUSH_ALL && copy_from_user(&mem, arg, sizeof(mem)))
		return -EFAULT;
	switch (cmd) {
	case MTK_VCU_MVA_ALLOC:
		ret = vcu_alloc_buffer(file, &mem);
		break;
	case MTK_VCU_MVA_FREE:
		ret = vcu_free_buffer(file, &mem);
		break;
	case MTK_VCU_CACHE_FLUSH_ALL:
	case MTK_VCU_CACHE_FLUSH:
	case MTK_VCU_CACHE_INVALIDATE:
		return vcu_sync_buffer(file, cmd, &mem);
	default:
		return -ENOTTY;
	}
	if (ret)
		return ret;
	if (copy_to_user(arg, &mem, sizeof(mem))) {
		if (cmd == MTK_VCU_MVA_ALLOC)
			vcu_free_buffer(file, &mem);
		return -EFAULT;
	}
	return 0;
}

static void vcu_buffer_open(struct vm_area_struct *vma)
{
	struct vcu_buffer *buf = vma->vm_private_data;

	atomic_inc(&buf->mappings);
}

static void vcu_buffer_close(struct vm_area_struct *vma)
{
	struct vcu_buffer *buf = vma->vm_private_data;

	atomic_dec(&buf->mappings);
}

static const struct vm_operations_struct vcu_dma_vm_ops = {
	.open = vcu_buffer_open,
	.close = vcu_buffer_close,
};

int mtk_vcu_dma_mmap(struct file *file, struct vm_area_struct *vma)
{
	u64 offset = (u64)vma->vm_pgoff << PAGE_SHIFT;
	struct vcu_buffer *buf;
	int ret;

	if (vma->vm_pgoff > (MTK_VCU_MVA_CACHED + DMA_BIT_MASK(33)) >> PAGE_SHIFT)
		return -EINVAL;
	if (offset >= MTK_VCU_MVA_CACHED)
		offset -= MTK_VCU_MVA_CACHED;
	else if (offset >= MTK_VCU_MVA_BASE)
		offset -= MTK_VCU_MVA_BASE;
	else
		return -EINVAL;

	guard(mutex)(&pool_lock);
	buf = vcu_find_buffer(file, offset, vma->vm_end - vma->vm_start);
	if (!buf)
		return -ENOENT;
	vma->vm_pgoff = ((offset | SZ_4G) - buf->dma) >> PAGE_SHIFT;
	ret = dma_mmap_coherent(buf->dev, vma, buf->cpu, buf->dma, PAGE_ALIGN(buf->len));
	if (ret)
		return ret;
	vma->vm_private_data = buf;
	vma->vm_ops = &vcu_dma_vm_ops;
	vcu_buffer_open(vma);
	return 0;
}

static int vcu_dma_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct iommu_domain *domain = iommu_get_domain_for_dev(dev);
	struct device *peer;
	unsigned int i;
	int ret;

	if (!domain || !iommu_is_dma_domain(domain) || !domain->geometry.force_aperture ||
	    domain->geometry.aperture_start != SZ_4G ||
	    upper_32_bits(domain->geometry.aperture_end) != 1)
		return dev_err_probe(dev, -ENODEV, "requires second 4 GiB IOVA region\n");
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(33));
	if (ret)
		return dev_err_probe(dev, ret, "33-bit DMA unavailable\n");

	guard(mutex)(&pool_lock);
	peer = vcu_dma_device();
	if (peer && domain != iommu_get_domain_for_dev(peer))
		return dev_err_probe(dev, -EXDEV, "codec DMA domain mismatch\n");
	for (i = 0; i < ARRAY_SIZE(engines); i++) {
		if (!engines[i]) {
			if (IS_ENABLED(CONFIG_VIDEO_MEDIATEK_MT6885_VENC) &&
			    of_device_is_compatible(dev->of_node, "mediatek,mt6885-venc")) {
				ret = mt6885_venc_register(pdev);
				if (ret)
					return ret;
			}
			engines[i] = dev;
			dev_info(dev, "shared codec DMA region ready\n");
			return 0;
		}
	}
	return -ENOSPC;
}

static void vcu_dma_remove(struct platform_device *pdev)
{
	struct vcu_buffer *buf;
	unsigned int i;

	guard(mutex)(&pool_lock);
	for (i = 0; i < ARRAY_SIZE(engines); i++)
		if (engines[i] == &pdev->dev)
			engines[i] = NULL;
	/* The arm64 DMA-IOMMU mmap pins the pages until the last VMA closes. */
	list_for_each_entry(buf, &buffers, list)
		if (buf->dev == &pdev->dev)
			vcu_unmap_buffer(buf);
}

static const struct of_device_id vcu_dma_match[] = {
	{ .compatible = "mediatek,mt6885-venc" },
	{ .compatible = "mediatek,mt6885-venc-c1" },
	{ .compatible = "mediatek,mt6885-vdec" },
	{ .compatible = "mediatek,mt6885-vdec-lat" },
	{}
};

static struct platform_driver vcu_dma_driver = {
	.probe = vcu_dma_probe,
	.remove = vcu_dma_remove,
	.driver = {
		.name = "mtk-vcu-dma",
		.suppress_bind_attrs = true,
		.of_match_table = vcu_dma_match,
	},
};
builtin_platform_driver(vcu_dma_driver);
