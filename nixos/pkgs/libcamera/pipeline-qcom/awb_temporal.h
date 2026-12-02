/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "awb_locus.h"

namespace libcamera::qcom {

struct QtiAwbTemporalConfiguration {
	float startupSpeed;
	int32_t startupFrames;
	float defaultSpeed;
};

struct QtiAwbTemporalResult {
	QtiAwbPoint point;
	float cct;
	float speed;
	uint32_t startupActive;
};

class QtiAwbTemporalConvergence
{
public:
	explicit QtiAwbTemporalConvergence(QtiAwbTemporalConfiguration config)
		: config_(config)
	{
	}

	void reset() { startupActive_ = true; }

	QtiAwbTemporalResult run(int32_t frame, QtiAwbPoint target, float confidence,
				 QtiAwbPoint previousFiltered, QtiAwbPoint previousTarget,
				 const QtiAwbLocus &locus, float registeredSpeed = 0.0f)
	{
		if (startupActive_ && frame > config_.startupFrames)
			startupActive_ = false;
		float speed = startupActive_ ? config_.startupSpeed
					     : (registeredSpeed > 0 ? registeredSpeed : config_.defaultSpeed);
		speed = std::min(speed, 1.0f);
		/* Invalid decisions retain the prior target while filtering continues. */
		if (target.rg == 0 || target.bg == 0 || confidence == 0)
			target = previousTarget;
		QtiAwbPoint point{
			std::fma(speed, target.rg, (1.0f - speed) * previousFiltered.rg),
			std::fma(speed, target.bg, (1.0f - speed) * previousFiltered.bg),
		};
		return { point, locus.evaluate(point).cct, speed, startupActive_ };
	}

private:
	QtiAwbTemporalConfiguration config_;
	bool startupActive_ = true;
};

} /* namespace libcamera::qcom */
