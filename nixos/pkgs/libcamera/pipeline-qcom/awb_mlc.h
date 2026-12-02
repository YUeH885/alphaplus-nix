/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <cstdint>
#include <utility>

#include "awb_zones.h"

namespace libcamera::qcom {

struct QtiAwbMlcRegion {
	uint32_t valid;
	bool excluded;
};

class QtiAwbImx520Mlc
{
public:
	QtiAwbImx520Mlc(QtiAwbCoordinateTable<1> detection,
			QtiAwbCoordinateTable<3> exclusion)
		: detection_(std::move(detection)), exclusion_(std::move(exclusion))
	{
	}

	void reset()
	{
		detected_ = 0;
	}

	template<typename Calibrate>
	void startFrame(float lux, unsigned int samples, float trigger15, Calibrate calibrate)
	{
		detectionCoordinates_ = qtiAwbEvaluateCoordinates(detection_, &lux);
		/* The exclusion tree uses trigger indices 0, 5, 15 in the front profile. */
		float triggers[] = { lux, static_cast<float>(detected_) / samples, trigger15 };
		exclusionCoordinates_ = calibrate(QtiAwbGeometry::Rectangle,
						qtiAwbEvaluateCoordinates(exclusion_, triggers));
	}

	/* The dispatcher supplies counts collected before MLC exclusion. */
	void finishFrame(unsigned int detected) { detected_ = detected; }

	QtiAwbMlcRegion process(float rg, float bg, float cct, uint32_t valid) const
	{
		bool excluded = qtiAwbZoneContains(QtiAwbGeometry::Rectangle,
						 exclusionCoordinates_, rg, bg, cct, valid);
		if (excluded)
			valid = 0;
		return { valid, excluded };
	}

	const QtiAwbCoordinates &detectionCoordinates() const { return detectionCoordinates_; }
	const QtiAwbCoordinates &exclusionCoordinates() const { return exclusionCoordinates_; }

private:
	QtiAwbCoordinateTable<1> detection_;
	QtiAwbCoordinateTable<3> exclusion_;
	QtiAwbCoordinates detectionCoordinates_{};
	QtiAwbCoordinates exclusionCoordinates_{};
	unsigned int detected_ = 0;
};

} /* namespace libcamera::qcom */
