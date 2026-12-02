/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cstdint>

namespace libcamera::qcom {

inline std::array<uint32_t, 256> lgAeHistogram(const std::array<uint32_t, 1024> &raw)
{
	std::array<uint32_t, 256> result{};
	for (unsigned int i = 0; i < result.size(); i++)
		for (unsigned int j = 0; j < 4; j++)
			result[i] += raw[i * 4 + j] & 0x01ffffff;
	return result;
}

} /* namespace libcamera::qcom */
