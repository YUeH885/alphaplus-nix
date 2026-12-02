/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cstdint>

#include "lg_awb_types.h"

namespace libcamera::qcom {

inline float lgAwbProduct(float a, float b)
{
	/* Match the factory's separate multiplication and addition rounding. */
	volatile float result = a * b;
	return result;
}

inline float lgAwbTriangle(int value, const std::array<int16_t, 4> &knots)
{
	if (value <= knots[0] || value >= knots[3])
		return 0;
	if (value < knots[1])
		return static_cast<float>(value - knots[0]) / (knots[1] - knots[0]);
	if (value <= knots[2])
		return 1;
	return 1.0f - static_cast<float>(value - knots[2]) / (knots[3] - knots[2]);
}

inline int32_t lgAwbColourTemperature(LgAwbPoint point)
{
	float n = point.y == 0.1858f ? 0 : (point.x - 0.332f) / (point.y - 0.1858f);
	float cubic = lgAwbProduct(lgAwbProduct(lgAwbProduct(n, -449.0f), n), n);
	float square = lgAwbProduct(lgAwbProduct(n, 3525.0f), n);
	float linear = lgAwbProduct(n, -6823.3f);
	return static_cast<int32_t>(((square + cubic) + linear) + 5520.83f);
}

inline uint32_t lgAwbIlluminant(int32_t cct)
{
	return cct >= 7000 ? 0 : cct >= 5750 ? 1 : cct > 4500 ? 2 :
		cct > 3428 ? 3 : cct > 2578 ? 4 : 5;
}

} /* namespace libcamera::qcom */
