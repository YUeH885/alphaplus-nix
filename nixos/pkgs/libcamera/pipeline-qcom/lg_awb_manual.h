/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <cmath>
#include <limits>

#include "lg_awb_colour.h"
#include "lg_awb_math.h"

namespace libcamera::qcom {

inline LgAwbPoint lgAwbProjectWhitePoint(const LgAwbColour &colour, LgAwbPoint point)
{
	const auto &references = colour.ideal();
	LgAwbPoint selected = references.front();
	double nearest = std::numeric_limits<double>::max();
	for (unsigned int i = 0; i + 1 < references.size(); i++) {
		auto a = references[i], b = references[i + 1];
		double dx = static_cast<double>(b.x) - a.x;
		double dy = static_cast<double>(b.y) - a.y;
		double length = std::fma(dx, dx, dy * dy);
		double numerator = std::fma(static_cast<double>(point.x) - a.x, dx,
					    (static_cast<double>(point.y) - a.y) * dy);
		double t = std::clamp(numerator / length, 0.0, 1.0);
		double x = std::fma(t, dx, a.x), y = std::fma(t, dy, a.y);
		double ex = point.x - x, ey = point.y - y;
		double distance = std::fma(ex, ex, ey * ey);
		if (distance < nearest) {
			nearest = distance;
			selected = { static_cast<float>(x), static_cast<float>(y) };
		}
	}
	return selected;
}

inline LgAwbRatios lgAwbRatiosForTemperature(const LgAwbColour &colour, int32_t cct)
{
	const auto &locus = colour.ideal();
	const auto &nominal = colour.nominalRgb();
	LgAwbRatios nearest = nominal.front();
	int nearestDistance = std::numeric_limits<int>::max();
	for (unsigned int i = 0; i < locus.size(); ++i) {
		int temperature = lgAwbColourTemperature(locus[i]);
		int distance = std::abs(temperature - cct);
		if (distance < nearestDistance) {
			nearestDistance = distance;
			nearest = nominal[i];
		}
		if (i + 1 == locus.size())
			break;

		int nextTemperature = lgAwbColourTemperature(locus[i + 1]);
		if (temperature == nextTemperature ||
		    cct < std::min(temperature, nextTemperature) ||
		    cct > std::max(temperature, nextTemperature))
			continue;

		float factor = static_cast<float>(cct - temperature) / (nextTemperature - temperature);
		return { std::lerp(nominal[i].red, nominal[i + 1].red, factor),
			 std::lerp(nominal[i].blue, nominal[i + 1].blue, factor) };
	}
	return nearest;
}

inline int32_t lgAwbManualColourTemperature(const LgAwbColour &colour, LgAwbRatios ratios)
{
	auto point = colour.fromRgb(ratios);
	/* Arbitrary manual gains can lie outside the temperature formula's white-point domain. */
	return lgAwbColourTemperature(lgAwbProjectWhitePoint(colour, { point.x, point.y }));
}

} /* namespace libcamera::qcom */
