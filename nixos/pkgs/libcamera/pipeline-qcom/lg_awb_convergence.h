/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

#include "lg_awb_colour.h"
#include "lg_awb_math.h"

namespace libcamera::qcom {

struct LgAwbGainTiming {
	int32_t counter, frames;
};

struct LgAwbConvergenceControls {
	unsigned int path, mode, flashState;
	bool fastRequest, startup, afRequest;
	std::optional<LgAwbGainTiming> timing;
};

struct LgAwbGainFilterState {
	LgAwbRgb rgb{};
	int32_t cct = 0;
	unsigned int previousPath = 0, stickyPath = 0;
};

struct LgAwbConvergenceResult {
	LgAwbRgb rgb;
	int32_t cct;
	unsigned int state;
	float factor;
	LgAwbXyY colour;
};

class LgAwbConvergence
{
public:
	explicit LgAwbConvergence(const std::array<float, 6> &factors, LgAwbGainFilterState history = {})
		: factors_(factors), history_(history)
	{
	}

	void reset() { history_ = {}; }

	LgAwbConvergenceResult update(LgAwbRgb target, int32_t cct,
				      const LgAwbConvergenceControls &controls, const LgAwbColour &colour)
	{
		if (controls.startup || history_.rgb[0] < 1e-6f || history_.rgb[1] < 1e-6f || history_.rgb[2] < 1e-6f) {
			history_.rgb = target;
			history_.cct = cct;
			return { target, cct, 1, 1.0f, colour.fromRgb({ target[1] / target[0], target[1] / target[2] }) };
		}
		float alpha = factors_[0];
		if (controls.path == history_.previousPath) {
			if (history_.stickyPath == 4)
				alpha = factors_[2];
			else if (history_.stickyPath == 5)
				alpha = factors_[3];
		} else if (controls.path == 4 || history_.previousPath == 4) {
			history_.stickyPath = 4;
		} else if (controls.path == 5 || history_.previousPath == 5) {
			history_.stickyPath = 5;
		}
		history_.previousPath = controls.path;
		float red = std::abs(1.0f - (target[1] / target[0]) / (history_.rgb[1] / history_.rgb[0]));
		float blue = std::abs(1.0f - (target[1] / target[2]) / (history_.rgb[1] / history_.rgb[2]));
		unsigned int state = !controls.startup && red < 0.01f && blue < 0.01f ? 2 : 1;
		if (state == 2)
			history_.stickyPath = 0;
		if (controls.mode != 1)
			alpha = factors_[4];
		else if (controls.fastRequest)
			alpha = 0.99f;
		else if (controls.startup)
			alpha = factors_[1];
		else if (controls.flashState >= 1 && controls.flashState <= 3)
			alpha = factors_[5];
		else if (controls.flashState == 4 || controls.afRequest)
			alpha = factors_[1];
		else if (controls.timing && controls.timing->counter <= controls.timing->frames)
			alpha = 1.0f / controls.timing->frames;
		else if (!(alpha > 0))
			alpha = 0.02f;
		LgAwbConvergenceResult result;
		result.state = state;
		result.factor = alpha;
		float inverse = 1.0f - alpha;
		for (unsigned int channel = 0; channel < target.size(); channel++)
			result.rgb[channel] = lgAwbProduct(target[channel], alpha) + lgAwbProduct(history_.rgb[channel], inverse);
		result.cct = static_cast<int32_t>(lgAwbProduct(static_cast<float>(cct), alpha) +
			lgAwbProduct(static_cast<float>(history_.cct), inverse));
		history_.rgb = result.rgb;
		history_.cct = result.cct;
		result.colour = colour.fromRgb({ result.rgb[1] / result.rgb[0], result.rgb[1] / result.rgb[2] });
		return result;
	}

	const LgAwbGainFilterState &history() const { return history_; }

private:
	std::array<float, 6> factors_;
	LgAwbGainFilterState history_;
};

} /* namespace libcamera::qcom */
