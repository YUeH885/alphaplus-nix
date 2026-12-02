/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cstddef>
#include <vector>

#include "awb_weights.h"

namespace libcamera::qcom {

template<std::size_t Width>
std::array<float, Width> qtiAwbBlendValues(const std::array<float, Width> &first,
					 const std::array<float, Width> &last, float coefficient)
{
	std::array<float, Width> result;
	for (std::size_t i = 0; i < Width; i++)
		result[i] = qtiAwbBlend(first[i], last[i], coefficient);
	return result;
}

template<unsigned int Depth, std::size_t Width>
struct QtiAwbTriggerTable {
	using Value = QtiAwbTriggerTable<Depth - 1, Width>;
	std::vector<QtiAwbWeightZone<Value>> zones;
};

template<std::size_t Width>
struct QtiAwbTriggerTable<1, Width> {
	using Value = std::array<float, Width>;
	std::vector<QtiAwbWeightZone<Value>> zones;
};

template<unsigned int Depth, std::size_t Width>
std::array<float, Width> qtiAwbEvaluateTrigger(const QtiAwbTriggerTable<Depth, Width> &table,
					     const float *triggers)
{
	const auto &zones = table.zones;
	auto evaluate = [triggers](const typename QtiAwbTriggerTable<Depth, Width>::Value &value) {
		if constexpr (Depth == 1)
			return value;
		else
			return qtiAwbEvaluateTrigger(value, triggers + 1);
	};
	/* Scene and coordinate tables include the upper endpoint, unlike weight curves. */
	for (std::size_t i = 0; i + 1 < zones.size(); i++) {
		if (*triggers <= zones[i].end)
			return evaluate(zones[i].value);
		if (*triggers < zones[i + 1].start) {
			float coefficient = 1.0f - (*triggers - zones[i].end) /
						  (zones[i + 1].start - zones[i].end);
			return qtiAwbBlendValues(evaluate(zones[i].value),
						evaluate(zones[i + 1].value), coefficient);
		}
	}
	return evaluate(zones.back().value);
}

} /* namespace libcamera::qcom */
