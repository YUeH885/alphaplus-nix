/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include "lg_awb_dnn.h"

namespace libcamera::qcom {

inline std::array<LgAwbDnnPolicy, 2> lgAwbDnnPolicies()
{
	return { {
		{ true, 0.100000001f, { 1.0f, 1.0f }, 0.280000001f, { 160, 180, 700, 700 }, 10 },
		{ true, 0.100000001f, { 1.0f, 1.0f }, 0.5f, { 160, 180, 700, 700 }, 10 },
	} };
}

} /* namespace libcamera::qcom */
