#include "proxy.h"

#include <errno.h>
#include <libhexagonrpc/fastrpc.h>
#include <libhexagonrpc/interfaces/remotectl.def>
#include <libhexagonrpc/session.h>
#include <misc/fastrpc.h>
#include <stdio.h>
#include <sys/ioctl.h>

enum {
	PROXY_INITIALIZE = 0,
	PROXY_DEPTH_INIT = 1,
	PROXY_SDK_INIT = 2,
	PROXY_DSP_INIT = 4,
	PROXY_DSP_DEINIT = 5,
};

static int proxy_open(struct face_proxy *proxy)
{
	char name[] = "face_proxy";
	char error[256] = {0};
	uint32_t status = 0;

	proxy->fd = hexagonrpc_fd_from_env();
	if (proxy->fd < 0)
		return -ENODEV;

	int ret = fastrpc2(&remotectl_open_def, proxy->fd, REMOTECTL_HANDLE,
			   (uint32_t)sizeof(name), name, &proxy->handle, &status,
			   (uint32_t)sizeof(error), error);
	if (ret == -1)
		ret = -errno;
	if (ret || status) {
		fprintf(stderr, "FastRPC open %s failed (%d, %#x): %.*s\n",
			name, ret, ret ? 0 : status, (int)sizeof(error), error);
		return ret ? ret : -EIO;
	}
	proxy->is_open = true;
	return 0;
}

static int proxy_call(const struct face_proxy *proxy, uint32_t scalar,
		      const struct fastrpc_invoke_args *args)
{
	struct fastrpc_invoke request = {
		.handle = proxy->handle,
		.sc = scalar,
		.args = (uintptr_t)args,
	};
	int ret = ioctl(proxy->fd, FASTRPC_IOCTL_INVOKE, &request);

	if (ret == -1)
		ret = -errno;
	if (ret)
		fprintf(stderr, "Face3D FastRPC method %u failed (%d)\n",
			REMOTE_SCALARS_METHOD(scalar), ret);
	return ret;
}

static int proxy_vote(struct face_proxy *proxy, bool enable)
{
	int ret = proxy_call(proxy, REMOTE_SCALARS_MAKE(enable ? PROXY_DSP_INIT :
						       PROXY_DSP_DEINIT, 0, 0), NULL);
	if (!ret)
		proxy->voted = enable;
	return ret;
}

static void proxy_dma_args(struct fastrpc_invoke_args *args,
			   const struct face_buffer buffers[PROXY_BUFFER_COUNT])
{
	for (size_t i = 0; i < PROXY_BUFFER_COUNT; i++)
		args[i] = (struct fastrpc_invoke_args){
			.fd = buffers[i].fd,
			.length = buffers[i].size,
			.attr = FASTRPC_ATTR_NOMAP,
		};
}

int proxy_init(struct face_proxy *proxy,
	       const struct face_buffer sdk[PROXY_BUFFER_COUNT],
	       const struct face_buffer depth[PROXY_BUFFER_COUNT],
	       uint32_t calibration_size, uint32_t model_size)
{
	int ret = proxy_open(proxy);
	if (ret)
		return ret;

	ret = proxy_vote(proxy, true);
	if (ret)
		return ret;

	struct fastrpc_invoke_args args[1 + PROXY_BUFFER_COUNT];
	proxy_dma_args(args, sdk);
	ret = proxy_call(proxy, REMOTE_SCALARS_MAKEX(0, PROXY_INITIALIZE, 0, 0,
						    PROXY_BUFFER_COUNT, 0), args);
	if (ret)
		return ret;

	args[0] = (struct fastrpc_invoke_args){
		.ptr = (uintptr_t)&calibration_size, .length = sizeof(calibration_size), .fd = -1,
	};
	proxy_dma_args(args + 1, depth);
	ret = proxy_call(proxy, REMOTE_SCALARS_MAKEX(0, PROXY_DEPTH_INIT, 1, 0,
						    PROXY_BUFFER_COUNT, 0), args);
	if (ret)
		return ret;

	args[0].ptr = (uintptr_t)&model_size;
	ret = proxy_call(proxy, REMOTE_SCALARS_MAKE(PROXY_SDK_INIT, 1, 0), args);
	if (ret)
		return ret;

	return proxy_vote(proxy, false);
}

int proxy_close(struct face_proxy *proxy)
{
	if (!proxy->is_open)
		return 0;

	/*
	 * Do not invoke face_proxy_finalize (method 7): under mainline FastRPC
	 * it faults in the static Face3D PD cache invalidation path and crashes
	 * the CDSP. Only release any vote left over from a failed init.
	 */
	int ret = 0;
	if (proxy->voted) {
		ret = proxy_vote(proxy, false);
		if (ret == -EPIPE)
			return ret;
	}

	char error[256] = {0};
	uint32_t status = 0;
	int close_ret = fastrpc2(&remotectl_close_def, proxy->fd, REMOTECTL_HANDLE,
				 proxy->handle, &status, (uint32_t)sizeof(error), error);
	if (close_ret == -1)
		close_ret = -errno;
	if (close_ret || status)
		fprintf(stderr, "FastRPC close face_proxy failed (%d, %#x): %.*s\n",
			close_ret, close_ret ? 0 : status, (int)sizeof(error), error);

	if (ret)
		return ret;
	return status && !close_ret ? -EIO : close_ret;
}
