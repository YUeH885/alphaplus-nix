/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cstdint>

#include "awb_triggers.h"

namespace libcamera::qcom {

using QtiAwbCoordinates = std::array<float, 6>;

enum class QtiAwbGeometry {
	Rectangle,
	Triangle,
	Cct,
};

inline bool qtiAwbZoneContains(QtiAwbGeometry geometry, const QtiAwbCoordinates &c,
			       float rg, float bg, float cct, uint32_t valid)
{
	switch (geometry) {
	case QtiAwbGeometry::Rectangle:
		return c[0] <= rg && rg <= c[2] && c[3] <= bg && bg <= c[1];
	case QtiAwbGeometry::Triangle: {
		float dx = c[2] - c[0];
		float dy = c[3] - c[1];
		float ex = c[4] - c[0];
		float ey = c[5] - c[1];
		/* Keep the factory cross-product order at strict triangle boundaries. */
		float denominator = std::fma(dx, ey, -(dy * ex));
		float first = std::fma(dy, rg, -(dx * bg));
		float firstOrigin = std::fma(c[0], dy, -(dx * c[1]));
		float v = -(first - firstOrigin) / denominator;
		float second = std::fma(ey, rg, -(ex * bg));
		float secondOrigin = std::fma(c[0], ey, -(c[1] * ex));
		float u = (second - secondOrigin) / denominator;
		return u > 0 && v > 0 && u + v < 1;
	}
	case QtiAwbGeometry::Cct:
		return valid == 1 && c[0] <= cct && cct <= c[1];
	}
	return false;
}

inline QtiAwbCoordinates qtiAwbBlendCoordinates(const QtiAwbCoordinates &first,
					       const QtiAwbCoordinates &last,
					       float coefficient)
{
	return qtiAwbBlendValues(first, last, coefficient);
}

template<unsigned int Depth>
using QtiAwbCoordinateTable = QtiAwbTriggerTable<Depth, 6>;

template<unsigned int Depth>
QtiAwbCoordinates qtiAwbEvaluateCoordinates(const QtiAwbCoordinateTable<Depth> &table,
					   const float *triggers)
{
	return qtiAwbEvaluateTrigger(table, triggers);
}

} /* namespace libcamera::qcom */
