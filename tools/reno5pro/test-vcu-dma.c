// SPDX-License-Identifier: GPL-2.0-only
/* Check VCU work-buffer allocation and the ARM32 service's two mmap aliases. */
#include <nolibc.h>
#include <linux/mtk-vcu.h>
#include <linux/mtk-vcu-gce.h>

static void fail(const char *step)
{
	char msg[120];

	snprintf(msg, sizeof(msg), "CPH2201 VCU DMA %s failed errno %d\n", step, errno);
	write(1, msg, strlen(msg));
	exit(1);
}

static void *map(int fd, size_t size, uint64_t offset)
{
	return mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, offset);
}

static void test_scratch(int fd, int other, int page)
{
	static const char ok[] = "CPH2201 VCU scratch pages and GCE bounds passed\n";
	static struct mtk_vcu_gce_cmds cmds;
	struct mtk_vcu_gce_submit req = { .commands = (uintptr_t)&cmds };
	struct mtk_vcu_memory mem = { .len = page };
	uint8_t *a, *b;
	uint64_t offset;

	if (ioctl(fd, MTK_VCU_PA_ALLOC, &mem)) {
		if (errno == ENOTTY)
			return;
		fail("scratch allocate");
	}
	if (!mem.tag || mem.len != page || mem.iova || mem.pa % page ||
	    mem.pa < MTK_VCU_SCRATCH_BASE || mem.pa >= MTK_VCU_SCRATCH_END)
		fail("scratch handle");
	offset = MTK_VCU_PA_BASE + mem.pa;
	if (map(other, page, mem.pa) != MAP_FAILED || errno != ENOENT)
		fail("scratch owner");
	if (map(fd, 2 * page, offset) != MAP_FAILED || errno != EINVAL)
		fail("scratch bounds");
	a = map(fd, page, mem.pa);
	b = map(fd, page, offset);
	if (a == MAP_FAILED || b == MAP_FAILED || a[0] || b[page - 1])
		fail("scratch map");
	a[page - 1] = 0x56;
	if (b[page - 1] != 0x56 || munmap(a, page))
		fail("scratch alias");
	if (!ioctl(fd, MTK_VCU_PA_FREE, &mem) || errno != EBUSY)
		fail("scratch mapped release");
	if (munmap(b, page) || ioctl(fd, MTK_VCU_PA_FREE, &mem) || mem.pa || mem.tag)
		fail("scratch free");
	if (map(fd, page, offset) != MAP_FAILED || errno != ENOENT)
		fail("scratch released allocation");
	cmds.count = MTK_VCU_GCE_MAX_CMDS + 1;
	if (!ioctl(fd, MTK_VCU_GCE_FLUSH, &req) || errno != EINVAL)
		fail("GCE command count");
	write(1, ok, sizeof(ok) - 1);
}

int main(void)
{
	static const char ok[] = "CPH2201 VCU DMA allocation, aliases and bounds passed\n";
	int page = getpagesize();
	struct mtk_vcu_memory mem, bad;
	uint8_t *a, *b;
	uint64_t offset;
	int fd, other;

	if (page <= 0)
		fail("page size");
	fd = open("/dev/vcu", O_RDWR);
	other = open("/dev/vcu", O_RDWR);
	if (fd < 0 || other < 0)
		fail("open");
	mem = (struct mtk_vcu_memory) { .len = 2 * page };
	if (ioctl(fd, MTK_VCU_MVA_ALLOC, &mem) || !mem.tag || mem.pa ||
	    mem.iova > UINT32_MAX || mem.len != 2 * page)
		fail("allocate");
	offset = MTK_VCU_MVA_BASE + mem.iova;
	if (map(other, page, offset) != MAP_FAILED || errno != ENOENT)
		fail("owner");
	if (map(fd, mem.len + page, offset) != MAP_FAILED || errno != ENOENT)
		fail("bounds");
	a = map(fd, mem.len, offset);
	b = map(fd, page, MTK_VCU_MVA_CACHED + mem.iova + page);
	if (a == MAP_FAILED || b == MAP_FAILED)
		fail("map");
	if (a[0] || b[page - 1])
		fail("zeroing");
	a[page] = 0x4b;
	if (ioctl(fd, MTK_VCU_CACHE_FLUSH, &mem) || b[0] != 0x4b)
		fail("first alias");
	b[page - 1] = 0xb4;
	if (ioctl(fd, MTK_VCU_CACHE_INVALIDATE, &mem) || a[mem.len - 1] != 0xb4)
		fail("second alias");
	if (!ioctl(fd, MTK_VCU_MVA_FREE, &mem) || errno != EBUSY)
		fail("mapped release");
	if (munmap(a, mem.len) || munmap(b, page))
		fail("unmap");
	bad = mem;
	bad.tag++;
	if (!ioctl(fd, MTK_VCU_MVA_FREE, &bad) || errno != ENOENT)
		fail("wrong tag");
	if (ioctl(fd, MTK_VCU_MVA_FREE, &mem) || mem.iova || mem.tag)
		fail("free");
	if (map(fd, page, offset) != MAP_FAILED || errno != ENOENT)
		fail("released allocation");
	test_scratch(fd, other, page);
	close(other);
	close(fd);
	write(1, ok, sizeof(ok) - 1);
	return 0;
}
