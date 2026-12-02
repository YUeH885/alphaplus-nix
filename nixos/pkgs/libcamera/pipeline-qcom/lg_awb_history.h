/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "lg_awb_math.h"

namespace libcamera::qcom {

struct LgAwbGainSample {
	LgAwbRgb rgb{};
	int32_t cct = 0;
	uint32_t illuminant = 0;
};

struct LgAwbHistoryConfiguration {
	unsigned int capacity;
	float maximumFlatMetric, initialMaximumFlatMetric;
};

enum class LgAwbHistoryKind { Initial, Rolling };

struct LgAwbHistoryControls {
	bool startup, grayValid, aeSettled;
	unsigned int flashState;
	float flatMetric;
};

class LgAwbHistory
{
public:
	explicit LgAwbHistory(const LgAwbHistoryConfiguration &config)
		: config_(config), rolling_(config.capacity), initial_(config.capacity)
	{
	}

	void reset()
	{
		rollingCount_ = initialCount_ = next_ = 0;
		rollingCounts_ = initialCounts_ = {};
	}

	void update(LgAwbRgb rgb, int32_t cct, const LgAwbHistoryControls &controls)
	{
		if (controls.startup || !controls.grayValid || !controls.aeSettled || controls.flashState ||
		    !(controls.flatMetric < config_.maximumFlatMetric))
			return;
		LgAwbGainSample sample{ rgb, cct, lgAwbIlluminant(cct) };
		if (rollingCount_ == config_.capacity)
			rollingCounts_[rolling_[next_].illuminant]--;
		else
			rollingCount_++;
		rolling_[next_] = sample;
		rollingCounts_[sample.illuminant]++;
		if (initialCount_ < config_.capacity && controls.flatMetric < config_.initialMaximumFlatMetric) {
			initial_[initialCount_++] = sample;
			initialCounts_[sample.illuminant]++;
		}
		next_ = (next_ + 1) % config_.capacity;
	}

	std::optional<LgAwbGainSample> lookup(LgAwbHistoryKind kind, bool skipped = false) const
	{
		bool initial = kind == LgAwbHistoryKind::Initial;
		if (!initial && (skipped || rollingCount_ < 15))
			return std::nullopt;
		const auto &histogram = initial ? initialCounts_ : rollingCounts_;
		const auto &samples = initial ? initial_ : rolling_;
		unsigned int size = initial ? initialCount_ : rollingCount_;
		unsigned int illuminant = std::max_element(histogram.begin(), histogram.end()) - histogram.begin();
		LgAwbGainSample result{};
		int cct = 0;
		for (unsigned int i = 0; i < size; i++) {
			if (samples[i].illuminant != illuminant)
				continue;
			for (unsigned int channel = 0; channel < result.rgb.size(); channel++)
				result.rgb[channel] += samples[i].rgb[channel];
			cct += samples[i].cct;
		}
		unsigned int count = histogram[illuminant];
		for (float &value : result.rgb)
			value /= count;
		/* FCVTZS produces zero for the empty initial table's NaN CCT mean. */
		result.cct = count ? static_cast<int32_t>(static_cast<float>(cct) / count) : 0;
		result.illuminant = illuminant;
		return result;
	}

	unsigned int size(LgAwbHistoryKind kind) const
	{
		return kind == LgAwbHistoryKind::Initial ? initialCount_ : rollingCount_;
	}
	const std::array<uint32_t, 6> &counts(LgAwbHistoryKind kind) const
	{
		return kind == LgAwbHistoryKind::Initial ? initialCounts_ : rollingCounts_;
	}
	unsigned int nextIndex() const { return next_; }

private:
	LgAwbHistoryConfiguration config_;
	std::vector<LgAwbGainSample> rolling_, initial_;
	std::array<uint32_t, 6> rollingCounts_{}, initialCounts_{};
	unsigned int rollingCount_ = 0, initialCount_ = 0, next_ = 0;
};

} /* namespace libcamera::qcom */
