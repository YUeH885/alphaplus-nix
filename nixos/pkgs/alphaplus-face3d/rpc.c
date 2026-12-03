#include <errno.h>
#include <limits.h>
#include <misc/fastrpc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

typedef union {
	struct { void *ptr; size_t len; } buf;
	struct { int fd; uint32_t offset; } dma;
} remote_arg;

struct dma_registration {
	int fd;
	uint32_t len;
	uint32_t attr;
	struct dma_registration *next;
};

static struct dma_registration *registrations;
static pthread_mutex_t registration_lock = PTHREAD_MUTEX_INITIALIZER;

static struct dma_registration **find_registration(int fd)
{
	struct dma_registration **slot = &registrations;

	while (*slot && (*slot)->fd != fd)
		slot = &(*slot)->next;
	return slot;
}

int remote_register_dma_handle_attr(int fd, uint32_t len, uint32_t attr)
{
	if (fd < 0 || (attr & ~FASTRPC_ATTR_NOMAP) || (len && lseek(fd, 0, SEEK_END) < len))
		return -EINVAL;

	int ret = 0;
	pthread_mutex_lock(&registration_lock);
	struct dma_registration **slot = find_registration(fd);
	if (!len) {
		if (*slot) {
			struct dma_registration *entry = *slot;
			*slot = entry->next;
			free(entry);
		}
	} else if (*slot) {
		/*
		 * Stock QAIC stubs call remote_register_dma_handle() (attr=0)
		 * after the HAL has already registered FASTRPC_ATTR_NOMAP.
		 */
		(*slot)->len = len;
		(*slot)->attr |= attr;
	} else {
		struct dma_registration *entry = malloc(sizeof(*entry));
		if (!entry)
			ret = -ENOMEM;
		else {
			*entry = (struct dma_registration){ .fd = fd, .len = len, .attr = attr };
			*slot = entry;
		}
	}
	pthread_mutex_unlock(&registration_lock);
	return ret;
}

int remote_register_dma_handle(int fd, uint32_t len)
{
	return remote_register_dma_handle_attr(fd, len, 0);
}

static void apply_dma_registration(struct fastrpc_invoke_args *arg)
{
	pthread_mutex_lock(&registration_lock);
	struct dma_registration **slot = find_registration(arg->fd);
	if (*slot) {
		arg->length = (*slot)->len;
		arg->attr = (*slot)->attr;
	}
	pthread_mutex_unlock(&registration_lock);
}

static int invoke(uint32_t handle, uint32_t scalar, struct fastrpc_invoke_args *args)
{
	const char *fd_env = getenv("HEXAGONRPC_FD");
	if (!fd_env || !*fd_env)
		return -ENODEV;
	char *end;
	long fd = strtol(fd_env, &end, 10);
	if (*end || fd < 0 || fd > INT_MAX)
		return -ENODEV;

	struct fastrpc_invoke request = {
		.handle = handle,
		.sc = scalar,
		.args = (uintptr_t)args,
	};
	int ret = ioctl(fd, FASTRPC_IOCTL_INVOKE, &request);
	if (ret == -1)
		return -errno;
	return ret;
}

#define REMOTE_SCALAR(method, inputs, outputs) ((method) << 24 | (inputs) << 16 | (outputs) << 8)
#define REMOTE_BUFFER(ptr_, len_) { .ptr = (uintptr_t)(ptr_), .length = (len_), .fd = -1 }

int remote_handle_open(const char *name, uint32_t *handle)
{
	char error[256] = {0};
	uint32_t input[] = { strlen(name) + 1, sizeof(error) };
	struct { uint32_t handle; int32_t status; } output = {0};
	struct fastrpc_invoke_args args[] = {
		REMOTE_BUFFER(input, sizeof(input)),
		REMOTE_BUFFER(name, input[0]),
		REMOTE_BUFFER(&output, sizeof(output)),
		REMOTE_BUFFER(error, sizeof(error)),
	};

	int ret = invoke(0, REMOTE_SCALAR(0, 2, 2), args);
	if (ret || output.status) {
		fprintf(stderr, "FastRPC open %s failed (%d, %d): %.*s\n",
			name, ret, output.status, (int)sizeof(error), error);
		return ret ? ret : output.status;
	}
	*handle = output.handle;
	return 0;
}

int remote_handle_close(uint32_t handle)
{
	char error[256] = {0};
	uint32_t input[] = { handle, sizeof(error) };
	int32_t status = 0;
	struct fastrpc_invoke_args args[] = {
		REMOTE_BUFFER(input, sizeof(input)),
		REMOTE_BUFFER(&status, sizeof(status)),
		REMOTE_BUFFER(error, sizeof(error)),
	};

	int ret = invoke(0, REMOTE_SCALAR(1, 1, 2), args);
	return ret ? ret : status;
}

int remote_handle_invoke(uint32_t handle, uint32_t scalar, const remote_arg *remote)
{
	unsigned int buffers = ((scalar >> 16) & 0xff) + ((scalar >> 8) & 0xff);
	unsigned int handles = ((scalar >> 4) & 0xf) + (scalar & 0xf);
	struct fastrpc_invoke_args args[510 + 30];

	for (unsigned int i = 0; i < buffers; i++)
		args[i] = (struct fastrpc_invoke_args)REMOTE_BUFFER(remote[i].buf.ptr, remote[i].buf.len);
	for (unsigned int i = buffers; i < buffers + handles; i++) {
		args[i] = (struct fastrpc_invoke_args){
			.ptr = remote[i].dma.offset,
			.fd = remote[i].dma.fd,
		};
		apply_dma_registration(&args[i]);
	}

	int ret = invoke(handle, scalar, args);
	if (ret)
		fprintf(stderr, "FastRPC invoke 0x%x/0x%x failed (%d)\n", handle, scalar, ret);
	return ret;
}
