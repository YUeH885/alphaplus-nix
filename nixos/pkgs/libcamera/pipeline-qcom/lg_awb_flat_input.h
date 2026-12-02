/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "lg_ae_flat.h"
#include "lg_ae_histogram.h"

namespace libcamera::qcom {

class LgAwbFlatInput
{
public:
	explicit LgAwbFlatInput(const LgAeFlatConfiguration &config) : flat_(config) {}

	void reset()
	{
		flat_.reset();
		frames_ = {};
		value_ = 0;
	}

	float update(uint64_t frame, const std::array<uint32_t, 1024> &histogram)
	{
		const auto &result = flat_.process(lgAeHistogram(histogram));
		frames_[frame % frames_.size()] = Frame{ frame, result.metric };
		/* The plugin starts querying frame N-2 at N=3 and retains missing tags. */
		if (frame >= 3) {
			uint64_t requested = frame - 2;
			const auto &previous = frames_[requested % frames_.size()];
			if (previous && previous->sequence == requested)
				value_ = previous->metric;
		}
		return value_;
	}

	const LgAeFlatResult &current() const { return flat_.result(); }

private:
	struct Frame {
		uint64_t sequence;
		float metric;
	};

	LgAeFlat flat_;
	std::array<std::optional<Frame>, 3> frames_;
	float value_ = 0;
};

} /* namespace libcamera::qcom */
