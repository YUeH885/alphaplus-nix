/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cstdint>

#include "lg_awb_math.h"
#include "lg_awb_statistics.h"

namespace libcamera::qcom {

using LgAwbCategoryCounts = std::array<int16_t, 29>;

struct LgAwbAleConfiguration {
	bool enabled;
	std::array<int16_t, 2> countThresholds;
	std::array<int16_t, 4> luxKnots;
	int16_t reductionPercent;
	std::array<uint32_t, 2> countRange;
	std::array<std::array<uint32_t, 2>, 2> targetRanges;
};

struct LgAwbAleBoostConfiguration {
	bool enabled;
	std::array<int16_t, 4> luxKnots;
	int16_t increment;
	std::array<uint32_t, 2> targetRange;
};

struct LgAwbSceneWeightConfiguration {
	unsigned int additionalCount;
	std::array<uint32_t, 10> additionalLights;
	std::array<LgAwbAleConfiguration, 3> ale;
	LgAwbAleBoostConfiguration boost;
};

class LgAwbSceneWeights
{
public:
	explicit LgAwbSceneWeights(const LgAwbSceneWeightConfiguration &config)
		: config_(config)
	{
	}

	void reduce(LgAwbRegionWeights &weights, int lux, unsigned int flash,
		    const LgAwbCategoryCounts &counts, std::array<float, 3> &factors,
		    unsigned int mode = 0) const
	{
		for (unsigned int i = 0; i < config_.ale.size(); i++) {
			const auto &config = config_.ale[i];
			unsigned int current = i + 2;
			if ((mode && mode != current) || !config.enabled || (current == 4 && flash == 5))
				continue;
			int count = 0;
			for (unsigned int index = config.countRange[0]; index <= config.countRange[1]; index++)
				count += counts[index];
			if (current == 3)
				count += counts[18];
			for (unsigned int index = 0; index + 1 < config_.additionalCount; index++) {
				unsigned int light = config_.additionalLights[index];
				if ((current == 2 && (light == 1 || light == 2)) ||
				    (current == 3 && (light == 3 || light == 6)) || (current == 4 && light == 5))
					count += counts[19 + index];
			}
			float ramp = count < config.countThresholds[0] ? 0.0f :
				count > config.countThresholds[1] ? 1.0f :
				static_cast<float>(count - config.countThresholds[0]) /
				(config.countThresholds[1] - config.countThresholds[0]);
			float factor = 1.0f - lgAwbProduct(lgAwbProduct(config.reductionPercent, 0.01f),
				lgAwbProduct(ramp, lgAwbTriangle(lux, config.luxKnots)));
			factors[i] = factor;
			auto apply = [&weights, factor](unsigned int index) {
				for (auto &group : weights)
					group[index] = lgAwbProduct(group[index], factor);
			};
			for (auto range : config.targetRanges)
				if (range[0] != 29 && range[1] != 29)
					for (unsigned int index = range[0]; index <= range[1]; index++)
						apply(index);
			for (unsigned int index = 0; index < config_.additionalLights.size(); index++) {
				unsigned int light = config_.additionalLights[index];
				if ((current == 2 && light >= 3 && light <= 6) ||
				    (current == 3 && light == 5) || (current == 4 && light < 3))
					apply(19 + index);
			}
		}
	}

	float boost(LgAwbRegionWeights &weights, int lux, bool outdoor, bool flashOn, unsigned int led) const
	{
		const auto &config = config_.boost;
		float factor = config.enabled ? lgAwbTriangle(lux, config.luxKnots) : 0;
		if (outdoor && !flashOn && !led && factor > 1e-6f) {
			float increment = lgAwbProduct(factor, config.increment);
			for (unsigned int group = 1; group < weights.size(); group++)
				for (unsigned int index = config.targetRange[0]; index <= config.targetRange[1]; index++)
					weights[group][index] += increment;
		}
		return factor;
	}

private:
	LgAwbSceneWeightConfiguration config_;
};

} /* namespace libcamera::qcom */
