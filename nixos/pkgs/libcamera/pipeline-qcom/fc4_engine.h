/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "lg_awb_colour.h"

namespace libcamera::qcom {

struct FC4Snapshot {
	uint64_t generation = 0;
	std::string sensorName;
	uint32_t statsSequence = 0;
	uint64_t timestampNs = 0;
	float luxIndex = 0.0f;
	uint32_t stableCount = 0;
	float currentLuma = 0.0f;
	float targetLuma = 0.0f;
	std::array<std::array<float, 3>, 3072> bgRgb{};
	LgAwbWhiteBalanceCalibration calibration{};
};

struct FC4Result {
	uint64_t generation = 0;
	std::string sensorName;
	uint32_t statsSequence = 0;
	uint64_t timestampNs = 0;
	std::array<float, 4> iqmTuple{};
	std::array<float, 4> classProbabilities{};
	std::array<float, 6> metadata{};
	float filteredOutdoorProb = 0.0f;
	float estR = 0.0f;
	float estB = 0.0f;
	int topClass1 = 0;
	float topConf1 = 0.0f;
	int finalClass = 0;
	float durationMs = 0.0f;
};

class FC4Engine
{
public:
	explicit FC4Engine(const std::string &modelDir = "/etc/camera/iqm");
	~FC4Engine();

	bool isAvailable() const;
	void reset(const std::string &sensorName, uint64_t generation);
	bool submitSnapshot(FC4Snapshot &&snapshot);
	bool hasResult(const std::string &sensorName, uint64_t currentGeneration) const;
	std::optional<FC4Result> popResult(const std::string &sensorName, uint64_t currentGeneration);

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} /* namespace libcamera::qcom */
