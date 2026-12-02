/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "lg_awb_math.h"

namespace libcamera::qcom {

using LgAwbGainOffsets = std::array<LgAwbRatios, 6>;

struct LgAwbGainConfiguration {
	std::array<int16_t, 24> luxKnots;
	std::array<std::array<LgAwbGainOffsets, 24>, 2> offsets;
	std::array<float, 6> filterFactors;
	std::array<std::array<float, 2>, 3> limits;
	LgAwbRgb fallback;
};

class LgAwbGain
{
public:
	explicit LgAwbGain(const LgAwbGainConfiguration &config)
		: config_(config)
	{
	}

	LgAwbGainOffsets offsets(unsigned int selector, int lux) const
	{
		unsigned int region = std::lower_bound(config_.luxKnots.begin(), config_.luxKnots.end(), lux) -
			config_.luxKnots.begin();
		unsigned int first = region ? region - 1 : 0;
		unsigned int last = std::min<unsigned int>(region, config_.luxKnots.size() - 1);
		float t = first == last ? 0.0f : static_cast<float>(lux - config_.luxKnots[first]) /
			(config_.luxKnots[last] - config_.luxKnots[first]);
		LgAwbGainOffsets result;
		for (unsigned int i = 0; i < result.size(); i++) {
			auto a = config_.offsets[selector][first][i], b = config_.offsets[selector][last][i];
			result[i] = { a.red + lgAwbProduct(t, b.red - a.red),
				      a.blue + lgAwbProduct(t, b.blue - a.blue) };
		}
		return result;
	}

	static LgAwbRgb apply(LgAwbRgb rgb, int32_t cct, const LgAwbGainOffsets &offsets)
	{
		constexpr std::array<int32_t, 6> ccts{ 7500, 6500, 5000, 4000, 2856, 2300 };
		LgAwbRatios factor = offsets.back();
		if (cct >= ccts.front()) {
			factor = offsets.front();
		} else {
			for (unsigned int i = 1; i < ccts.size(); i++) {
				if (cct < ccts[i])
					continue;
				float t = static_cast<float>(cct - ccts[i]) / (ccts[i - 1] - ccts[i]);
				factor = { offsets[i].red + lgAwbProduct(t, offsets[i - 1].red - offsets[i].red),
					   offsets[i].blue + lgAwbProduct(t, offsets[i - 1].blue - offsets[i].blue) };
				break;
			}
		}
		rgb[0] = lgAwbProduct(rgb[0], factor.red);
		rgb[2] = lgAwbProduct(rgb[2], factor.blue);
		return rgb;
	}

	static bool invalid(const LgAwbRgb &rgb)
	{
		return !std::all_of(rgb.begin(), rgb.end(), [](float value) { return std::isfinite(value); }) ||
			(std::abs(rgb[0]) <= 1e-6f && std::abs(rgb[2]) <= 1e-6f) ||
			(rgb[0] >= 1.0f - 1e-6f && rgb[0] <= 1.0f + 1e-6f &&
			 rgb[2] >= 1.0f - 1e-6f && rgb[2] <= 1.0f + 1e-6f);
	}

	LgAwbRgb limit(LgAwbRgb rgb) const
	{
		if (invalid(rgb))
			rgb = config_.fallback;
		for (unsigned int channel = 0; channel < rgb.size(); channel++) {
			if (rgb[channel] < config_.limits[channel][0]) {
				float factor = config_.limits[channel][0] / rgb[channel];
				for (float &value : rgb)
					value = lgAwbProduct(value, factor);
			}
		}
		for (unsigned int channel = 0; channel < rgb.size(); channel++)
			rgb[channel] = std::min(rgb[channel], config_.limits[channel][1]);
		return rgb;
	}

private:
	LgAwbGainConfiguration config_;
};

} /* namespace libcamera::qcom */
