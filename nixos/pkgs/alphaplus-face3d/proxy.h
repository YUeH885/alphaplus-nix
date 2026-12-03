#ifndef ALPHAPLUS_FACE3D_PROXY_H
#define ALPHAPLUS_FACE3D_PROXY_H

#include <stdbool.h>
#include <stdint.h>

enum { PROXY_BUFFER_COUNT = 5 };

struct face_buffer {
	int fd;
	uint32_t size;
};

struct face_proxy {
	int fd;
	uint32_t handle;
	bool is_open;
	bool voted;
};

int proxy_init(struct face_proxy *proxy,
	       const struct face_buffer sdk[PROXY_BUFFER_COUNT],
	       const struct face_buffer depth[PROXY_BUFFER_COUNT],
	       uint32_t calibration_size, uint32_t model_size);
int proxy_close(struct face_proxy *proxy);

#endif
