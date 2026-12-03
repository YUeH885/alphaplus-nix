#include <dlfcn.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

struct hw_module;
struct hw_device;

struct hw_methods {
	int (*open)(const struct hw_module *, const char *, struct hw_device **);
};

struct hw_module {
	uint32_t tag;
	uint16_t module_version;
	uint16_t hal_version;
	const char *id;
	const char *name;
	const char *author;
	const struct hw_methods *methods;
};

struct hw_device {
	uint32_t tag;
	uint32_t version;
	struct hw_module *module;
	uint64_t reserved[12];
	int (*close)(struct hw_device *);
};

static void enable_android_logs(void)
{
	void *log = dlopen("liblog.so", RTLD_NOW | RTLD_GLOBAL);
	if (!log)
		return;

	typedef void (*log_callback)(const void *);
	void (*set_logger)(log_callback) = dlsym(log, "__android_log_set_logger");
	log_callback logger = dlsym(log, "__android_log_stderr_logger");
	if (set_logger && logger)
		set_logger(logger);
	int (*set_priority)(int) = dlsym(log, "__android_log_set_minimum_priority");
	if (set_priority)
		set_priority(5); /* ANDROID_LOG_WARN */
}

int main(void)
{
	sigset_t stop;
	sigemptyset(&stop);
	sigaddset(&stop, SIGTERM);
	sigaddset(&stop, SIGINT);
	if (sigprocmask(SIG_BLOCK, &stop, NULL))
		return EXIT_FAILURE;

	enable_android_logs();
	void *library = dlopen("/vendor/lib64/hw/facerecognition.msmnile.so", RTLD_NOW | RTLD_LOCAL);
	if (!library) {
		fprintf(stderr, "Cannot load the stock Face3D HAL: %s\n", dlerror());
		return EXIT_FAILURE;
	}
	const struct hw_module *module = dlsym(library, "HMI");
	if (!module || !module->methods || !module->methods->open) {
		fprintf(stderr, "The stock Face3D HAL module is unavailable\n");
		return EXIT_FAILURE;
	}

	struct hw_device *device = NULL;
	int ret = module->methods->open(module, NULL, &device);
	if (ret || !device) {
		fprintf(stderr, "The stock Face3D HAL failed to initialize (%d)\n", ret);
		return EXIT_FAILURE;
	}
	fprintf(stderr, "Stock Face3D HAL initialized (version 0x%x)\n", device->version);
	int signal;
	ret = sigwait(&stop, &signal);
	if (device->close)
		ret |= device->close(device);
	return ret ? EXIT_FAILURE : EXIT_SUCCESS;
}
