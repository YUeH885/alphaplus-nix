/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <cmath>

#include "lg_awb_colour.h"
#include "lg_awb_history.h"

namespace libcamera::qcom {

enum class LgAwbGainSource : uint32_t {
	None = 0, Gray = 1, History = 2, Previous = 3, Scd = 4, Dtb = 5, Ohe = 6, Foe = 9, Dnn = 11,
};

struct LgAwbGainTarget {
	LgAwbRgb rgb{};
	int32_t cct = 0;
	LgAwbGainSource source = LgAwbGainSource::None;
};

inline void lgAwbBlendGain(LgAwbGainTarget &target, const LgAwbRgb &reference, int32_t cct, float weight)
{
	float retained = 1.0f - weight;
	for (unsigned int channel = 0; channel < target.rgb.size(); channel++)
		target.rgb[channel] = lgAwbProduct(weight, reference[channel]) +
			lgAwbProduct(retained, target.rgb[channel]);
	target.cct = static_cast<int32_t>(lgAwbProduct(weight, cct) + lgAwbProduct(retained, target.cct));
}

class LgAwbTarget
{
public:
	void reset()
	{
		target_ = {};
		previous_ = {};
		previousCct_ = 0;
	}

	const LgAwbGainTarget &select(const LgAwbColour &colour, const LgAwbHistory &history,
				     LgAwbXyY gray, int32_t cct, uint32_t &grayValid,
				     bool skipped, unsigned int flashState = 0)
	{
		if (grayValid == 1) {
			auto ratios = colour.toRgb(gray);
			if (std::abs(ratios.red) <= 1e-6f || std::abs(ratios.blue) <= 1e-6f) {
				grayValid = 0;
			} else {
				target_ = { { 1.0f / ratios.red, 1, 1.0f / ratios.blue }, cct, LgAwbGainSource::Gray };
				previousCct_ = cct;
			}
		}
		if (!grayValid) {
			auto sample = history.lookup(LgAwbHistoryKind::Rolling, skipped);
			if (sample) {
				target_ = { sample->rgb, sample->cct, LgAwbGainSource::History };
				previousCct_ = sample->cct;
			} else {
				target_ = { previous_, previousCct_, LgAwbGainSource::Previous };
			}
		}
		if (flashState == 0 || flashState == 5)
			previous_ = target_.rgb;
		return target_;
	}

private:
	LgAwbGainTarget target_;
	LgAwbRgb previous_{};
	int32_t previousCct_ = 0;
};

} /* namespace libcamera::qcom */
