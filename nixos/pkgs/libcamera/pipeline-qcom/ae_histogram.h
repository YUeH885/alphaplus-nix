/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <optional>
#include <span>

namespace libcamera::qcom {

/* Titan 175 nonuniform BHIST bins encode the upper edge in the 12-bit domain. */
constexpr unsigned int bhistBinValue12(unsigned int bin)
{
	if (bin < 512)
		return bin;
	if (bin < 640)
		return 4 * bin - 1533;
	return 8 * bin - 4089;
}

struct AeHistogramParams {
	float minTargetRatio;
	float maxTargetRatio;
	float brightLow;
	float brightHigh;
	float darkLow;
	float darkHigh;
	std::array<float, 2> pushupRange;
	std::array<float, 2> pushdownRange;
	std::array<float, 2> darkRange;
};

struct AeHistogramZone {
	float start;
	float end;
	AeHistogramParams params;
};

struct AeHistogramTuning {
	bool enabled;
	float filterFactor;
	std::array<AeHistogramZone, 5> zones;
};

inline AeHistogramParams aeHistogramParams(const AeHistogramTuning &tuning, float lux)
{
	const auto &zones = tuning.zones;
	for (unsigned int i = 0; i + 1 < zones.size(); i++) {
		if (lux < zones[i].end)
			return zones[i].params;
		if (lux >= zones[i + 1].start)
			continue;
		float t = (lux - zones[i].end) / (zones[i + 1].start - zones[i].end);
		const auto &a = zones[i].params;
		const auto &b = zones[i + 1].params;
		auto mix = [t](float x, float y) { return std::fma(y - x, t, x); };
		auto range = [&mix](const auto &x, const auto &y) {
			return std::array{ mix(x[0], y[0]), mix(x[1], y[1]) };
		};
		return { mix(a.minTargetRatio, b.minTargetRatio),
			 mix(a.maxTargetRatio, b.maxTargetRatio),
			 mix(a.brightLow, b.brightLow), mix(a.brightHigh, b.brightHigh),
			 mix(a.darkLow, b.darkLow), mix(a.darkHigh, b.darkHigh),
			 range(a.pushupRange, b.pushupRange),
			 range(a.pushdownRange, b.pushdownRange),
			 range(a.darkRange, b.darkRange) };
	}
	return zones.back().params;
}

class BhistDistribution
{
public:
	BhistDistribution(std::span<const uint32_t, 1024> bins, uint64_t total)
	{
		uint64_t count = 0;
		float moment = 0.0f;
		for (unsigned int i = 0; i < bins.size(); i++) {
			count += bins[i];
			moment = std::fma(static_cast<float>(bins[i]),
					  static_cast<float>(bhistBinValue12(i)), moment);
			cdf_[i] = static_cast<float>(count) / static_cast<float>(total);
			moment_[i] = moment / static_cast<float>(total);
		}
	}

	float mean8(float lower, float upper) const
	{
		return (integral(upper) - integral(lower)) / (upper - lower) / 16.0f;
	}

private:
	float integral(float percentile) const
	{
		if (percentile == 0.0f)
			return 0.0f;
		unsigned int i = std::lower_bound(cdf_.begin(), cdf_.end(), percentile) -
				 cdf_.begin();
		float previous = i ? cdf_[i - 1] : 0.0f;
		float previousMoment = i ? moment_[i - 1] : 0.0f;
		float t = (percentile - previous) / (cdf_[i] - previous);
		return std::fma(moment_[i] - previousMoment, t, previousMoment);
	}

	std::array<float, 1024> cdf_;
	std::array<float, 1024> moment_;
};

class AeHistogramTarget
{
public:
	void reset() { bounds_.reset(); }

	float process(const AeHistogramTuning &tuning,
		      std::span<const uint32_t, 1024> bins,
		      float lux, float reference, float target)
	{
		if (!tuning.enabled)
			return target;
		uint64_t total = std::accumulate(bins.begin(), bins.end(), uint64_t{ 0 });
		if (!total)
			return target;

		AeHistogramParams params = aeHistogramParams(tuning, lux);
		BhistDistribution histogram(bins, total);
		float up = std::max(0.1f, histogram.mean8(1.0f - params.pushupRange[1],
							1.0f - params.pushupRange[0]));
		float down = std::max(0.1f, histogram.mean8(1.0f - params.pushdownRange[1],
							  1.0f - params.pushdownRange[0]));
		float dark = std::max(0.1f, histogram.mean8(params.darkRange[0],
							  params.darkRange[1]));
		std::array<float, 4> bounds = { reference * (params.brightLow / up),
					       reference * (params.brightHigh / down),
					       reference * (params.darkLow / dark),
					       reference * (params.darkHigh / dark) };
		if (bounds[0] > bounds[1])
			std::swap(bounds[0], bounds[1]);
		if (bounds_) {
			for (unsigned int i = 0; i < bounds.size(); i++)
				bounds[i] = std::fma((*bounds_)[i] - bounds[i],
						     tuning.filterFactor, bounds[i]);
		}
		bounds_ = bounds;

		float lower, upper;
		if (bounds[1] < bounds[2]) {
			lower = bounds[1];
			upper = bounds[2];
		} else if (bounds[0] < bounds[2]) {
			lower = bounds[2];
			upper = std::min(bounds[1], bounds[3]);
		} else if (bounds[1] < bounds[3]) {
			lower = bounds[0];
			upper = bounds[1];
		} else if (bounds[0] < bounds[3]) {
			lower = bounds[0];
			upper = bounds[3];
		} else {
			lower = bounds[3];
			upper = bounds[0];
		}
		return std::clamp(std::clamp(target, lower, upper),
				  params.minTargetRatio * target, params.maxTargetRatio * target);
	}

private:
	std::optional<std::array<float, 4>> bounds_;
};

} /* namespace libcamera::qcom */
