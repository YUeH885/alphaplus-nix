#include "proxy.h"
#include "qsee.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/dma-heap.h>
#include <linux/tee.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
	SDK_MODEL = 1,
	DEPTH_CALIBRATION = 0,
	FACEID_REGISTER = 0,
	FACEID_COPY_TO_SECURE = 3,
	FACEID_BUFFER_PROTECTED = 2,
	UPLOAD_SIZE = 1024 * 1024,
};

struct faceid_request {
	uint32_t opcode;
	uint32_t secure_address[2];
	uint32_t secure_size;
	uint32_t secure_offset;
	uint32_t reserved[2];
	uint32_t buffer_type;
	uint32_t upload_address[2];
	uint32_t upload_size;
	uint32_t upload_offset;
	uint32_t copy_size;
	uint32_t padding[3];
};

_Static_assert(sizeof(struct faceid_request) == 64, "FaceID request size");
_Static_assert(offsetof(struct faceid_request, secure_address) == 4, "Secure address offset");
_Static_assert(offsetof(struct faceid_request, upload_address) == 32, "Upload address offset");

static int faceid_send(const struct qsee_app *app, const struct face_buffer *buffer,
		       const struct qsee_shm *upload, uint32_t offset, uint32_t size)
{
	struct tee_ioctl_shm_register_fd_data import = { .fd = buffer->fd };
	int fd = ioctl(app->fd, TEE_IOC_SHM_REGISTER_FD, &import);
	if (fd < 0)
		return -errno;

	struct faceid_request request = {
		.opcode = upload ? FACEID_COPY_TO_SECURE : FACEID_REGISTER,
		.secure_size = buffer->size,
		.secure_offset = offset,
		.buffer_type = FACEID_BUFFER_PROTECTED,
		.upload_size = upload ? UPLOAD_SIZE : 0,
		.copy_size = size,
	};
	struct qsee_patch patches[] = {
		{ offsetof(struct faceid_request, secure_address), import.id, import.size },
		{ offsetof(struct faceid_request, upload_address), upload ? upload->id : 0, UPLOAD_SIZE },
	};

	int ret = qsee_send(app, &request, request.opcode, patches, upload ? 2 : 1);
	close(fd);
	return ret;
}

static int allocate_buffers(const struct qsee_app *faceid, int heap,
			    struct face_buffer buffers[PROXY_BUFFER_COUNT])
{
	for (size_t i = 0; i < PROXY_BUFFER_COUNT; i++) {
		struct dma_heap_allocation_data allocation = {
			.len = buffers[i].size,
			.fd_flags = O_RDWR | O_CLOEXEC,
		};
		if (ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &allocation) < 0)
			return -errno;

		buffers[i].fd = allocation.fd;
		int ret = faceid_send(faceid, &buffers[i], NULL, 0, 0);
		if (ret)
			return ret;
	}
	return 0;
}

static int upload_file(const struct qsee_app *faceid, const struct face_buffer *buffer,
		       const struct qsee_shm *upload, const char *path, uint32_t *size)
{
	FILE *file = fopen(path, "re");
	if (!file)
		return -errno;

	int ret = 0;
	struct stat st;
	if (fstat(fileno(file), &st) < 0) {
		ret = -errno;
		goto done;
	}
	if (st.st_size <= 0 || st.st_size > buffer->size) {
		ret = -EINVAL;
		goto done;
	}

	for (uint32_t offset = 0; offset < st.st_size;) {
		uint32_t chunk = st.st_size - offset;
		if (chunk > UPLOAD_SIZE)
			chunk = UPLOAD_SIZE;
		if (fread(upload->data, 1, chunk, file) != chunk) {
			ret = -EIO;
			goto done;
		}

		ret = faceid_send(faceid, buffer, upload, offset, chunk);
		if (ret)
			goto done;
		offset += chunk;
	}
	*size = st.st_size;

done:
	fclose(file);
	if (ret)
		fprintf(stderr, "Cannot upload Face3D data from %s (%d)\n", path, ret);
	return ret;
}

static int prepare_buffers(const struct qsee_app *faceid,
			   struct face_buffer sdk[PROXY_BUFFER_COUNT],
			   struct face_buffer depth[PROXY_BUFFER_COUNT])
{
	int heap = open("/dev/dma_heap/protected,cdsp", O_RDONLY | O_CLOEXEC);
	if (heap < 0)
		return -errno;

	int ret = allocate_buffers(faceid, heap, sdk);
	if (!ret)
		ret = allocate_buffers(faceid, heap, depth);
	close(heap);
	return ret;
}

static void close_buffers(struct face_buffer buffers[PROXY_BUFFER_COUNT])
{
	for (size_t i = 0; i < PROXY_BUFFER_COUNT; i++)
		if (buffers[i].fd >= 0)
			close(buffers[i].fd);
}

int main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "Usage: %s MODEL TOF_CALIBRATION\n", argv[0]);
		return EXIT_FAILURE;
	}

	sigset_t stop;
	sigemptyset(&stop);
	sigaddset(&stop, SIGTERM);
	sigaddset(&stop, SIGINT);
	if (sigprocmask(SIG_BLOCK, &stop, NULL) < 0) {
		perror("Cannot block shutdown signals");
		return EXIT_FAILURE;
	}

	struct qsee_app faceid = { .fd = -1 };
	struct qsee_shm upload = {0};
	struct face_proxy proxy = {0};
	/* The LG HAL sets both the size and argument position of each buffer. */
	struct face_buffer sdk[PROXY_BUFFER_COUNT] = {
		{ -1, 0x1400000 }, { -1, 0x2300000 }, { -1, 0x20000 },
		{ -1, 0x10000 }, { -1, 0x50000 },
	};
	struct face_buffer depth[PROXY_BUFFER_COUNT] = {
		{ -1, 0x40000 }, { -1, 0x80000 }, { -1, 0x10000 },
		{ -1, 0x20000 }, { -1, 0x97000 },
	};
	uint32_t model_size, calibration_size;

	/* alphaplus-qsee-seccam64.service already holds the seccam64 TA loaded. */
	int ret = qsee_open(&faceid, "faceid64");
	if (!ret)
		ret = prepare_buffers(&faceid, sdk, depth);
	if (!ret)
		ret = qsee_alloc(&faceid, UPLOAD_SIZE, &upload);
	if (!ret)
		ret = upload_file(&faceid, &sdk[SDK_MODEL], &upload, argv[1], &model_size);
	if (!ret)
		ret = upload_file(&faceid, &depth[DEPTH_CALIBRATION], &upload, argv[2], &calibration_size);
	if (upload.data)
		munmap(upload.data, upload.size);
	if (!ret)
		ret = proxy_init(&proxy, sdk, depth, calibration_size, model_size);

	if (ret) {
		fprintf(stderr, "Face3D initialization failed (%d)\n", ret);
	} else {
		fprintf(stderr, "Face3D initialized (model %u bytes, ToF calibration %u bytes)\n",
			model_size, calibration_size);
		int signal;
		ret = sigwait(&stop, &signal);
	}

	int faceid_ret = qsee_close(&faceid);
	int proxy_ret = proxy_close(&proxy);
	close_buffers(depth);
	close_buffers(sdk);
	if (!ret && !faceid_ret && !proxy_ret) {
		fprintf(stderr, "Face3D closed\n");
		return EXIT_SUCCESS;
	}
	return EXIT_FAILURE;
}
