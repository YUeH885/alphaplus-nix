#include <errno.h>
#include <fcntl.h>
#include <linux/dma-heap.h>
#include <stddef.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define ION_CDSP_HEAP_MASK	(1U << 14)
#define ION_SYSTEM_HEAP_MASK	(1U << 27)
#define ION_FLAG_CACHED		(1U << 0)
#define ION_FLAG_CP_CDSP	(1U << 29)

int ion_open(void)
{
	return open("/dev/dma_heap", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

int ion_close(int fd)
{
	return close(fd);
}

int ion_alloc_fd(int ion_fd, size_t len, size_t align, unsigned int heap_mask,
		 unsigned int flags, int *fd)
{
	const char *heap_name;
	if (align != 4096 || !fd)
		return -EINVAL;
	if (heap_mask == ION_CDSP_HEAP_MASK && flags == ION_FLAG_CP_CDSP)
		heap_name = "protected,cdsp";
	else if (heap_mask == ION_SYSTEM_HEAP_MASK && flags == ION_FLAG_CACHED)
		heap_name = "system";
	else
		return -EINVAL;

	int heap = openat(ion_fd, heap_name, O_RDONLY | O_CLOEXEC);
	if (heap < 0)
		return -errno;
	struct dma_heap_allocation_data args = { .len = len, .fd_flags = O_RDWR | O_CLOEXEC };
	int ret = ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &args);
	if (ret)
		ret = -errno;
	else
		*fd = args.fd;
	close(heap);
	return ret;
}
