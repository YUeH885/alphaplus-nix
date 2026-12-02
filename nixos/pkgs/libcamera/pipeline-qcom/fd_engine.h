/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * Asynchronous wrapper around the SM8150 Titan 175 hardware FD501 accelerator
 * (/dev/qcom-fd) for real-time face detection on NV12 luma frames.
 */

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <linux/ioctl.h>
#include <linux/types.h>
#include <mutex>
#include <thread>
#include <vector>

#include <libcamera/geometry.h>

namespace libcamera::qcom {

namespace fd_uapi {

constexpr unsigned int kMaxFaces = 35;
constexpr uint32_t kFlagAllAngles = 1U << 0;

struct qcom_fd_face {
	__u16 center_x;
	__u16 center_y;
	__u16 size;
	__u16 confidence;
	__u16 roll;
	__s16 pose;
};

struct qcom_fd_detect {
	__u64 image_ptr;
	__u32 width;
	__u32 height;
	__u32 stride;
	__u32 min_face_size;
	__u32 threshold;
	__u32 flags;
	__u32 face_count;
	__u32 reserved;
	struct qcom_fd_face faces[kMaxFaces];
};

constexpr unsigned long kIocDetect = _IOWR('F', 0x01, struct qcom_fd_detect);

} /* namespace fd_uapi */

struct HardwareFace {
	Rectangle rect;
	uint8_t score = 0;
	int16_t pose = 0;
	uint16_t roll = 0;
};

class HardwareFdEngine
{
public:
	~HardwareFdEngine();

	bool start();
	void stop();
	bool isRunning() const;

	void submitNv12(const uint8_t *yData, uint32_t srcW, uint32_t srcH,
			uint32_t srcStride, const Rectangle &statsCrop,
			const Size &statsSize, bool allAngles);

	bool latestResults(std::vector<HardwareFace> &out) const;

private:
	void workerLoop();

	mutable std::mutex mutex_;
	std::condition_variable cv_;
	std::thread worker_;
	int fd_ = -1;
	bool running_ = false;
	bool stopRequested_ = false;
	bool hasPending_ = false;
	bool busy_ = false;
	std::chrono::steady_clock::time_point retryAfter_{};

	std::vector<uint8_t> pendingY_;
	uint32_t pendingW_ = 0;
	uint32_t pendingH_ = 0;
	Rectangle pendingCrop_;
	Size pendingStatsSize_;
	bool pendingAllAngles_ = false;

	std::vector<HardwareFace> results_;
	bool hasResults_ = false;
};

} /* namespace libcamera::qcom */
