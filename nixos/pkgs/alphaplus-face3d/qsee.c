#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/tee.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct qsee_handle {
	unsigned char *buffer;
	uint32_t buffer_size;
	int tee;
	uint32_t session;
	uint32_t shm_id;
	size_t map_size;
};
struct qsee_fd_info { int32_t fd; uint32_t offset; };

static int tee_call(int tee, unsigned long cmd, void *arg, size_t bytes)
{
	struct tee_ioctl_buf_data data = { .buf_ptr = (uintptr_t)arg, .buf_len = bytes };
	return ioctl(tee, cmd, &data);
}
int QSEECom_start_app(struct qsee_handle **out, const char *path, const char *name, uint32_t size)
{
	(void)path;
	if (!out || !name || size < strlen(name) + 1)
		return -EINVAL;

	int ret;
	struct qsee_handle *h = calloc(1, sizeof(*h));
	if (!h)
		return -ENOMEM;
	h->tee = open("/dev/tee0", O_CLOEXEC | O_RDWR);
	if (h->tee < 0) {
		ret = -errno;
		goto free_handle;
	}
	struct tee_ioctl_version_data version;
	if (ioctl(h->tee, TEE_IOC_VERSION, &version) < 0 || version.impl_id != TEE_IMPL_ID_QSEECOM) {
		ret = -ENODEV;
		goto close_tee;
	}
	struct tee_ioctl_shm_alloc_data alloc = { .size = size };
	int fd = ioctl(h->tee, TEE_IOC_SHM_ALLOC, &alloc);
	if (fd < 0) {
		ret = -errno;
		goto close_tee;
	}
	h->buffer = mmap(NULL, alloc.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	ret = -errno;
	close(fd);
	if (h->buffer == MAP_FAILED)
		goto close_tee;

	union {
		struct tee_ioctl_open_session_arg arg;
		unsigned char bytes[sizeof(struct tee_ioctl_open_session_arg) +
				    sizeof(struct tee_ioctl_param)];
	} request = {0};

	request.arg.num_params = 1;
	request.arg.params[0] = (struct tee_ioctl_param) {
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT,
		.b = strlen(name) + 1,
		.c = alloc.id,
	};
	memcpy(h->buffer, name, strlen(name) + 1);
	ret = tee_call(h->tee, TEE_IOC_OPEN_SESSION, &request.arg, sizeof(request.bytes));
	if (ret || request.arg.ret) {
		ret = ret ? -errno : -EIO;
		munmap(h->buffer, alloc.size);
		goto close_tee;
	}
	memset(h->buffer, 0, size);
	h->session = request.arg.session;
	h->shm_id = alloc.id;
	h->map_size = alloc.size;
	h->buffer_size = size;
	*out = h;
	return 0;

close_tee:
	close(h->tee);
free_handle:
	free(h);
	return ret;
}
int QSEECom_shutdown_app(struct qsee_handle **out)
{
	if (!out || !*out)
		return -EINVAL;
	struct qsee_handle *h = *out;
	struct tee_ioctl_close_session_arg close_session = { .session = h->session };
	int ret = ioctl(h->tee, TEE_IOC_CLOSE_SESSION, &close_session);
	if (ret)
		ret = -errno;
	munmap(h->buffer, h->map_size);
	close(h->tee);
	free(h);
	*out = NULL;
	return ret;
}
int QSEECom_set_bandwidth(struct qsee_handle *h, bool high)
{
	(void)high;
	/* The SM8150 QSEECom node declares qcom,no-clock-support. */
	return h ? 0 : -EINVAL;
}
static int sync_dma(int fd, uint64_t flags)
{
	struct dma_buf_sync sync = { .flags = flags };
	int ret;

	do {
		ret = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
	} while (ret && (errno == EINTR || errno == EAGAIN));
	return ret ? -errno : 0;
}

static int send_command(struct qsee_handle *h, const void *req, uint32_t req_len,
			void *rsp, uint32_t rsp_len, const struct qsee_fd_info *fds)
{
	const uintptr_t base = (uintptr_t)h->buffer;
	const size_t req_offset = (uintptr_t)req - base, rsp_offset = (uintptr_t)rsp - base;
	if (req_offset > h->buffer_size || req_len > h->buffer_size - req_offset ||
	    rsp_offset > h->buffer_size || rsp_len > h->buffer_size - rsp_offset)
		return -EINVAL;

	union {
		struct tee_ioctl_invoke_arg arg;
		unsigned char bytes[sizeof(struct tee_ioctl_invoke_arg) +
				    10 * sizeof(struct tee_ioctl_param)];
	} command = {0};

	command.arg.session = h->session;
	command.arg.num_params = 2;
	command.arg.params[0] = (struct tee_ioctl_param) {
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT,
		.a = req_offset,
		.b = req_len,
		.c = h->shm_id,
	};
	command.arg.params[1] = (struct tee_ioctl_param) {
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT,
		.a = rsp_offset,
		.b = rsp_len,
		.c = h->shm_id,
	};

	struct {
		int fd;
		int dma_fd;
		void *dma;
		void *copy;
		size_t size;
	} patches[4] = {0};
	size_t count = 0;
	int ret = 0;
	for (size_t i = 0; fds && i < 4; i++) {
		/* Stock callers zero-initialize unused ifd_data slots. */
		if (fds[i].fd <= 0)
			continue;

		struct tee_ioctl_shm_register_fd_data import = { .fd = fds[i].fd };
		int fd = ioctl(h->tee, TEE_IOC_SHM_REGISTER_FD, &import);
		if (fd >= 0) {
			patches[count].fd = fd;
		} else if (errno == EINVAL) {
			/* Non-protected dma-bufs must be staged through TEE shared memory. */
			const off_t len = lseek(fds[i].fd, 0, SEEK_END);
			if (len <= 0) {
				ret = -EINVAL;
				goto out;
			}
			void *dma = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fds[i].fd, 0);
			if (dma == MAP_FAILED) {
				ret = -errno;
				goto out;
			}
			struct tee_ioctl_shm_alloc_data alloc = { .size = len };
			fd = ioctl(h->tee, TEE_IOC_SHM_ALLOC, &alloc);
			if (fd < 0) {
				ret = -errno;
				munmap(dma, len);
				goto out;
			}
			void *copy = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			if (copy == MAP_FAILED) {
				ret = -errno;
				close(fd);
				munmap(dma, len);
				goto out;
			}
			patches[count].dma_fd = fds[i].fd;
			patches[count].dma = dma;
			patches[count].copy = copy;
			patches[count].size = len;
			ret = sync_dma(fds[i].fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
			if (!ret) {
				memcpy(copy, dma, len);
				ret = sync_dma(fds[i].fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
			}
			if (ret) {
				munmap(copy, len);
				munmap(dma, len);
				close(fd);
				goto out;
			}
			import.id = alloc.id;
			import.size = len;
			patches[count].fd = fd;
		} else {
			ret = -errno;
			goto out;
		}

		command.arg.params[command.arg.num_params++] = (struct tee_ioctl_param) {
			.attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT, .a = fds[i].offset, .b = 8,
		};
		command.arg.params[command.arg.num_params++] = (struct tee_ioctl_param) {
			.attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT, .b = import.size, .c = import.id,
		};
		count++;
	}
	ret = tee_call(h->tee, TEE_IOC_INVOKE, &command.arg,
		       sizeof(command.arg) + command.arg.num_params * sizeof(command.arg.params[0]));
	if (ret)
		ret = -errno;
	else if (command.arg.ret)
		ret = -EIO;

out:
	for (size_t i = 0; i < count; i++) {
		if (patches[i].dma) {
			if (!ret) {
				ret = sync_dma(patches[i].dma_fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
				if (!ret) {
					memcpy(patches[i].dma, patches[i].copy, patches[i].size);
					ret = sync_dma(patches[i].dma_fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
				}
			}
			munmap(patches[i].dma, patches[i].size);
			munmap(patches[i].copy, patches[i].size);
		}
		close(patches[i].fd);
	}
	if (ret)
		fprintf(stderr, "QSEECom request failed (%d, %#x)\n", ret, command.arg.ret);
	return ret;
}
int QSEECom_send_cmd(struct qsee_handle *h, const void *req, uint32_t req_len, void *rsp, uint32_t rsp_len)
{
	return h ? send_command(h, req, req_len, rsp, rsp_len, NULL) : -EINVAL;
}
int QSEECom_send_modified_cmd_64(struct qsee_handle *h, const void *req, uint32_t req_len,
			       void *rsp, uint32_t rsp_len, const struct qsee_fd_info *fds)
{
	return h ? send_command(h, req, req_len, rsp, rsp_len, fds) : -EINVAL;
}
