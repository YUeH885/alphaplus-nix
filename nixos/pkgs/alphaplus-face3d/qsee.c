#include "qsee.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/tee.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

enum { COMMAND_SIZE = 64, SESSION_BUFFER_SIZE = 1024, MAX_PATCHES = 2 };

static int tee_call(int fd, unsigned long command, void *args, size_t size)
{
	struct tee_ioctl_buf_data data = { .buf_ptr = (uintptr_t)args, .buf_len = size };

	return ioctl(fd, command, &data) < 0 ? -errno : 0;
}

int qsee_alloc(const struct qsee_app *app, size_t size, struct qsee_shm *shm)
{
	struct tee_ioctl_shm_alloc_data allocation = { .size = size };
	int fd = ioctl(app->fd, TEE_IOC_SHM_ALLOC, &allocation);

	if (fd < 0)
		return -errno;
	void *data = mmap(NULL, allocation.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	int ret = data == MAP_FAILED ? -errno : 0;
	close(fd);
	if (!ret)
		*shm = (struct qsee_shm){ data, allocation.size, allocation.id };
	return ret;
}

int qsee_open(struct qsee_app *app, const char *name)
{
	union {
		struct tee_ioctl_open_session_arg arg;
		unsigned char bytes[sizeof(struct tee_ioctl_open_session_arg) +
				    sizeof(struct tee_ioctl_param)];
	} request = {0};
	struct tee_ioctl_version_data version;
	size_t name_len = strlen(name) + 1;

	app->fd = open("/dev/tee0", O_CLOEXEC | O_RDWR);
	if (app->fd < 0)
		return -errno;

	int ret = ioctl(app->fd, TEE_IOC_VERSION, &version) < 0 ? -errno : 0;
	if (!ret && version.impl_id != TEE_IMPL_ID_QSEECOM)
		ret = -ENODEV;
	if (ret)
		goto close_fd;

	ret = qsee_alloc(app, SESSION_BUFFER_SIZE, &app->command);
	if (ret)
		goto close_fd;

	memcpy(app->command.data, name, name_len);
	request.arg.num_params = 1;
	request.arg.params[0] = (struct tee_ioctl_param){
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT,
		.b = name_len,
		.c = app->command.id,
	};
	ret = tee_call(app->fd, TEE_IOC_OPEN_SESSION, &request.arg, sizeof(request.bytes));
	if (!ret && request.arg.ret)
		ret = -EIO;
	if (ret) {
		munmap(app->command.data, app->command.size);
		goto close_fd;
	}

	app->session = request.arg.session;
	return 0;

close_fd:
	close(app->fd);
	app->fd = -1;
	fprintf(stderr, "Cannot open QSEE session for %s (%d, %#x)\n",
		name, ret, request.arg.ret);
	return ret;
}

int qsee_close(struct qsee_app *app)
{
	if (app->fd < 0)
		return 0;
	struct tee_ioctl_close_session_arg request = { .session = app->session };
	int ret = ioctl(app->fd, TEE_IOC_CLOSE_SESSION, &request) < 0 ? -errno : 0;

	munmap(app->command.data, app->command.size);
	close(app->fd);
	app->fd = -1;
	if (ret)
		fprintf(stderr, "Cannot close QSEE session (%d)\n", ret);
	return ret;
}

int qsee_send(const struct qsee_app *app, const void *request, unsigned int opcode,
	      const struct qsee_patch *patches, size_t count)
{
	union {
		struct tee_ioctl_invoke_arg arg;
		unsigned char bytes[sizeof(struct tee_ioctl_invoke_arg) +
				    (2 + 2 * MAX_PATCHES) * sizeof(struct tee_ioctl_param)];
	} call = {0};
	int32_t *response = (int32_t *)((char *)app->command.data + COMMAND_SIZE);

	if (count > MAX_PATCHES)
		return -EINVAL;

	memcpy(app->command.data, request, COMMAND_SIZE);
	memset(response, 0, COMMAND_SIZE);
	call.arg.session = app->session;
	call.arg.num_params = 2;
	call.arg.params[0] = (struct tee_ioctl_param){
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT,
		.b = COMMAND_SIZE,
		.c = app->command.id,
	};
	call.arg.params[1] = (struct tee_ioctl_param){
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT,
		.a = COMMAND_SIZE,
		.b = COMMAND_SIZE,
		.c = app->command.id,
	};

	for (size_t i = 0; i < count; i++) {
		call.arg.params[call.arg.num_params++] = (struct tee_ioctl_param){
			.attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT,
			.a = patches[i].offset,
			.b = sizeof(uint64_t),
		};
		call.arg.params[call.arg.num_params++] = (struct tee_ioctl_param){
			.attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT,
			.b = patches[i].size,
			.c = patches[i].id,
		};
	}

	int ret = tee_call(app->fd, TEE_IOC_INVOKE, &call.arg,
			   sizeof(call.arg) + call.arg.num_params * sizeof(call.arg.params[0]));
	if (ret || call.arg.ret || *response) {
		fprintf(stderr, "FaceID command %u failed (%d, %#x, %d)\n",
			opcode, ret, call.arg.ret, *response);
		return ret ? ret : -EIO;
	}
	return 0;
}
