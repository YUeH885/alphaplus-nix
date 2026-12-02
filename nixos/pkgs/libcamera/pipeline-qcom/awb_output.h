/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cmath>

#include "awb_locus.h"

namespace libcamera::qcom {

inline std::array<float, 3> qtiAwbRgbGains(QtiAwbPoint point)
{
	float scale = std::fmax(point.rg, 1.0f);
	scale = point.bg > scale ? point.bg : scale;
	return { scale / point.rg, scale, scale / point.bg };
}

class QtiAwbReferenceGains
{
public:
	explicit QtiAwbReferenceGains(const std::array<QtiAwbPoint, 15> &reference)
	{
		constexpr std::array<unsigned int, 8> indices{ 0, 1, 2, 3, 5, 7, 8, 9 };
		for (unsigned int i = 0; i < indices.size(); i++)
			gains_[i] = { 1.0f / reference[indices[i]].rg, 1.0f / reference[indices[i]].bg };
	}

	QtiAwbPoint fromCct(float cct) const
	{
		if (cct >= ccts_.front())
			return gains_.front();
		for (unsigned int i = 0; i + 1 < ccts_.size(); i++) {
			if (cct < ccts_[i + 1])
				continue;
			float cold = 1.0f - (cct - ccts_[i]) / (ccts_[i + 1] - ccts_[i]);
			/* The factory rounds the complementary coefficient before the FMA. */
			float warm = 1.0f - cold;
			return { std::fma(gains_[i].rg, cold, gains_[i + 1].rg * warm),
				 std::fma(gains_[i].bg, cold, gains_[i + 1].bg * warm) };
		}
		return gains_.back();
	}

private:
	static constexpr std::array<float, 8> ccts_{ 12000, 7500, 6500, 5000, 4000, 2850, 2300, 1500 };
	std::array<QtiAwbPoint, 8> gains_;
};

inline unsigned int qtiAwbLightId(float cct)
{
	constexpr std::array<float, 7> thresholds{ 8750, 7000, 6000, 4500, 3425, 2575, 1900 };
	constexpr std::array<unsigned int, 8> ids{ 0, 1, 2, 3, 5, 7, 8, 9 };
	for (unsigned int i = 0; i < thresholds.size(); i++)
		if (cct > thresholds[i])
			return ids[i];
	return ids.back();
}

} /* namespace libcamera::qcom */
