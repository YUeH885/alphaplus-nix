/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cmath>
#include <cstdint>

#include "lg_awb_gray.h"
#include "lg_awb_math.h"
#include "lg_awb_scene_weights.h"

namespace libcamera::qcom {

struct LgAwbGraySample {
	LgAwbXyY colour;
	float luma;
	uint32_t valid;
	LgAwbGrayDecision decision;
};

struct LgAwbSceneReweightConfiguration {
	bool enabled;
	std::array<int16_t, 4> luxKnots;
	float minimumDistance, maximumDistance, maximumLuma, minimumXDifference;
	int16_t reductionPercent;
};

struct LgAwbMean {
	LgAwbXyY colour;
	uint32_t illuminant;
	int32_t cct;
};

struct LgAwbGrayResult {
	LgAwbMean all{}, gray{};
	uint32_t grayValid = 0;
	uint32_t validCount = 0, grayCount = 0, rejectedCount = 0;
	float sceneFactor = 1, distance = 0;
};

class LgAwbGrayAggregate
{
public:
	explicit LgAwbGrayAggregate(const LgAwbSceneReweightConfiguration &config)
		: config_(config)
	{
	}

	void update(std::array<LgAwbGraySample, 3072> &samples, const LgAwbRegionWeights &weights,
		    LgAwbCategoryCounts &counts, int lux, unsigned int flash, unsigned int minimumGrayCount,
		    const std::array<LgAwbPoint, 17> &references, LgAwbGrayResult &result) const
	{
		LgAwbXyY all{}, gray{};
		int weightTotal = 0;
		result.validCount = result.grayCount = result.rejectedCount = 0;
		for (auto &sample : samples) {
			if (!valid(sample))
				continue;
			result.validCount++;
			add(all, sample.colour, 1);
			if (sample.decision.valid != 1)
				continue;
			int weight = quantize(weights[sample.decision.weightGroup][sample.decision.category]);
			if (!weight) {
				counts[sample.decision.category]--;
				counts[0]++;
				sample.decision.valid = sample.decision.weightGroup = sample.decision.category = 0;
				result.rejectedCount++;
			} else {
				result.grayCount++;
			}
			weightTotal += weight;
			add(gray, sample.colour, weight);
		}
		if (result.validCount)
			result.all = mean(all, result.validCount);
		result.grayValid = weightTotal && result.grayCount >= minimumGrayCount;
		if (result.grayValid)
			result.gray = mean(gray, weightTotal);
		float dx = result.gray.colour.x - result.all.colour.x;
		float dy = result.gray.colour.y - result.all.colour.y;
		result.distance = std::sqrt(lgAwbProduct(dx, dx) + lgAwbProduct(dy, dy));
		float upperX = lgAwbProduct(references[4].x + references[5].x, 0.5f);
		if (!config_.enabled || !result.grayValid || result.gray.colour.x > upperX || flash ||
		    std::abs(result.gray.colour.x) <= 1e-6f || result.distance < config_.minimumDistance)
			return;
		if (result.distance > config_.minimumDistance) {
			float distanceFactor = result.distance < config_.maximumDistance ?
				(result.distance - config_.minimumDistance) /
				(config_.maximumDistance - config_.minimumDistance) : 1.0f;
			result.sceneFactor = 1.0f - lgAwbProduct(lgAwbProduct(config_.reductionPercent, 0.01f),
				lgAwbProduct(lgAwbTriangle(lux, config_.luxKnots), distanceFactor));
		}
		gray = {};
		weightTotal = 0;
		for (const auto &sample : samples) {
			if (!valid(sample) || sample.decision.valid != 1)
				continue;
			float factor = sample.luma < config_.maximumLuma &&
				sample.colour.x < result.all.colour.x - config_.minimumXDifference ? result.sceneFactor : 1.0f;
			int weight = quantize(lgAwbProduct(factor, weights[sample.decision.weightGroup][sample.decision.category]));
			weightTotal += weight;
			add(gray, sample.colour, weight);
		}
		result.gray = mean(gray, weightTotal);
	}

private:
	static bool valid(const LgAwbGraySample &sample)
	{
		return sample.colour.x > 0 && sample.colour.y > 0 && sample.valid == 1;
	}

	static int quantize(float weight) { return static_cast<int>(weight + 0.5f); }

	static void add(LgAwbXyY &sum, LgAwbXyY value, int weight)
	{
		sum.x += lgAwbProduct(value.x, weight);
		sum.y += lgAwbProduct(value.y, weight);
		sum.luma += lgAwbProduct(value.luma, weight);
	}

	static LgAwbMean mean(LgAwbXyY sum, int count)
	{
		LgAwbXyY colour{ sum.x / count, sum.y / count, sum.luma / count };
		int32_t cct = lgAwbColourTemperature({ colour.x, colour.y });
		return { colour, lgAwbIlluminant(cct), cct };
	}

	LgAwbSceneReweightConfiguration config_;
};

} /* namespace libcamera::qcom */
