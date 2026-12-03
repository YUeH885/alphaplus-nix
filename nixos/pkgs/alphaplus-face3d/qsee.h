#ifndef ALPHAPLUS_FACE3D_QSEE_H
#define ALPHAPLUS_FACE3D_QSEE_H

#include <stddef.h>
#include <stdint.h>

struct qsee_shm {
	void *data;
	size_t size;
	uint32_t id;
};

struct qsee_app {
	int fd;
	uint32_t session;
	struct qsee_shm command;
};

struct qsee_patch {
	uint32_t offset;
	uint32_t id;
	size_t size;
};

int qsee_open(struct qsee_app *app, const char *name);
int qsee_close(struct qsee_app *app);
int qsee_alloc(const struct qsee_app *app, size_t size, struct qsee_shm *shm);
int qsee_send(const struct qsee_app *app, const void *request, unsigned int opcode,
	      const struct qsee_patch *patches, size_t count);

#endif
