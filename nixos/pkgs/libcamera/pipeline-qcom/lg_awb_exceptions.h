/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

#include "lg_awb_gain.h"
#include "lg_awb_gray.h"
#include "lg_awb_math.h"
#include "lg_awb_target.h"

namespace libcamera::qcom {

struct LgAwbOheConfiguration {
	bool enabled;
	std::array<int16_t, 2> lux, grayCount;
	LgAwbRatios reference;
	int16_t maximumPercent;
};

struct LgAwbDtbGainRegion {
	unsigned int reference;
	int16_t minimumCount;
	bool blockWhenGrayValid;
	std::array<LgAwbRatios, 24> coefficients;
};

struct LgAwbDtbConfiguration {
	std::array<unsigned int, 2> count;
	std::array<std::array<LgAwbDtbGainRegion, 10>, 2> regions;
	std::array<int16_t, 24> luxKnots;
	unsigned int additionalCount;
	std::array<LgAwbRatios, 11> additional;
	std::array<uint32_t, 10> additionalLights;
};

class LgAwbOhe
{
public:
	explicit LgAwbOhe(const LgAwbOheConfiguration &config)
		: config_(config)
	{
	}

	void reset() { weight_ = 0; }
	float weight() const { return weight_; }

	void apply(LgAwbGainTarget &target, const LgAwbColour &colour, int lux, int grayCount)
	{
		if (!config_.enabled)
			return;
		weight_ = lgAwbProduct(lgAwbProduct(config_.maximumPercent, 0.01f),
			lgAwbProduct(decreasing(lux, config_.lux), decreasing(grayCount, config_.grayCount)));
		if (weight_ <= 0)
			return;
		auto ratios = colour.nominalRgb()[2];
		LgAwbRgb reference{ config_.reference.red / ratios.red, 1, config_.reference.blue / ratios.blue };
		lgAwbBlendGain(target, reference, 5000, weight_);
		target.source = LgAwbGainSource::Ohe;
	}

private:
	static float decreasing(int value, const std::array<int16_t, 2> &range)
	{
		if (value < range[0])
			return 1;
		if (value > range[1])
			return 0;
		return 1.0f - static_cast<float>(value - range[0]) / (range[1] - range[0]);
	}

	LgAwbOheConfiguration config_;
	float weight_ = 0;
};

class LgAwbDtb
{
public:
	explicit LgAwbDtb(const LgAwbDtbConfiguration &config)
		: config_(config)
	{
	}

	void reset()
	{
		selection_ = 20;
	}

	unsigned int selection() const { return selection_; }

	std::optional<LgAwbRatios> apply(LgAwbGainTarget &target, const LgAwbColour &colour,
		   const LgAwbGrayReferences &references, const std::array<uint16_t, 20> &counts,
		   int lux, float validFraction, float latestGrayX, bool grayValid, bool blocked)
	{
		select(0, counts, validFraction);
		if (selection_ == 20)
			select(1, counts, validFraction);
		if (selection_ == 20)
			return std::nullopt;
		const auto &region = config_.regions[selection_ / 10][selection_ % 10];
		float boundary = lgAwbProduct(references.points[3].x + references.points[4].x, 0.5f);
		if ((region.blockWhenGrayValid && grayValid) || blocked ||
		    (region.reference == 5 && lux <= 349 && std::abs(latestGrayX) > 1e-6f && latestGrayX <= boundary) ||
		    region.reference >= 6 + config_.additionalCount) {
			selection_ = 20;
			return std::nullopt;
		}
		LgAwbRatios coefficients;
		unsigned int index = std::lower_bound(config_.luxKnots.begin(), config_.luxKnots.end(), lux) -
			config_.luxKnots.begin();
		if (index == 0 || index == config_.luxKnots.size()) {
			coefficients = region.coefficients[index ? index - 1 : 0];
		} else {
			float t = static_cast<float>(lux - config_.luxKnots[index - 1]) /
				(config_.luxKnots[index] - config_.luxKnots[index - 1]);
			auto first = region.coefficients[index - 1], last = region.coefficients[index];
			coefficients = { first.red + lgAwbProduct(t, last.red - first.red),
					  first.blue + lgAwbProduct(t, last.blue - first.blue) };
		}
		auto ratios = region.reference < 6 ? colour.nominalRgb()[region.reference] :
			config_.additional[region.reference - 6];
		target.rgb = { lgAwbProduct(1.0f / ratios.red, coefficients.red), 1,
			       lgAwbProduct(1.0f / ratios.blue, coefficients.blue) };
		unsigned int light = region.reference < 7 ? region.reference : config_.additionalLights[region.reference - 7];
		constexpr std::array<int32_t, 6> temperatures{ 7500, 6500, 5000, 4000, 2856, 2300 };
		target.cct = light < temperatures.size() ? temperatures[light] : 5000;
		target.source = LgAwbGainSource::Dtb;
		return coefficients;
	}

private:
	void select(unsigned int group, const std::array<uint16_t, 20> &counts, float fraction)
	{
		for (unsigned int i = 0; i < config_.count[group]; i++) {
			int threshold = static_cast<int>(lgAwbProduct(config_.regions[group][i].minimumCount, fraction) + 0.5f);
			if (static_cast<int16_t>(counts[group * 10 + i]) > threshold) {
				selection_ = group * 10 + i;
				break;
			}
		}
	}

	LgAwbDtbConfiguration config_;
	unsigned int selection_ = 20;
};

struct LgAwbFoeConfiguration {
	bool enabled;
	std::array<int16_t, 4> luxKnots, cctKnots;
	LgAwbRatios coefficients;
	int16_t maximumPercent;
};

struct LgAwbFoeControls {
	int lux;
	unsigned int led;
	bool outdoor, flashOn;
};

class LgAwbFoe
{
public:
	explicit LgAwbFoe(const LgAwbFoeConfiguration &config)
		: config_(config)
	{
	}

	void reset() { weight_ = 0; }
	float weight() const { return weight_; }

	void apply(LgAwbGainTarget &target, const LgAwbColour &colour, const LgAwbFoeControls &controls)
	{
		weight_ = config_.enabled ? lgAwbProduct(lgAwbProduct(config_.maximumPercent, 0.01f),
			lgAwbProduct(factor(controls.lux, config_.luxKnots), factor(target.cct, config_.cctKnots))) : 0;
		if (!config_.enabled || !controls.outdoor || controls.flashOn || controls.led || !(weight_ > 1e-6f))
			return;
		auto ratios = colour.nominalRgb()[2];
		LgAwbRgb reference{ 1.0f / ratios.red, 1, 1.0f / ratios.blue };
		lgAwbBlendGain(target, reference, 5000, weight_);
		target.rgb[0] = lgAwbProduct(target.rgb[0], config_.coefficients.red);
		target.rgb[2] = lgAwbProduct(target.rgb[2], config_.coefficients.blue);
		target.source = LgAwbGainSource::Foe;
	}

private:
	static float factor(int value, const std::array<int16_t, 4> &knots)
	{
		if (value <= knots[0])
			return 0;
		if (value < knots[1])
			return static_cast<float>(value - knots[0]) / (knots[1] - knots[0]);
		/* FOE keeps the plateau endpoint when its last two knots coincide. */
		if (value <= knots[2])
			return 1;
		if (value >= knots[3])
			return 0;
		return 1.0f - static_cast<float>(value - knots[2]) / (knots[3] - knots[2]);
	}

	LgAwbFoeConfiguration config_;
	float weight_ = 0;
};

struct LgAwbScdConfiguration {
	float minimumFlatMetric;
	std::array<int16_t, 2> lux;
	float historyWeight;
	LgAwbRatios coefficients;
};

struct LgAwbScdControls {
	int lux;
	unsigned int flashState, faceCount, usecase;
	int32_t grayCct;
	uint32_t grayIlluminant;
	bool aeSettled;
	float flatMetric;
};

enum class LgAwbScdStatus : uint32_t {
	InvalidHistoryGain = 0, LuxOrFlash = 1, FlatMetric = 2, Faces = 3,
	HistoryCount = 4, HistoryIlluminant = 5, AeUnsettled = 6, Usecase = 7,
	LowGrayCct = 8, GrayGeometry = 9, GrayCctRange = 11, Applied = 12,
};

struct LgAwbScdResult {
	LgAwbScdStatus status;
	std::optional<uint32_t> historyIlluminant;
};

class LgAwbScd
{
public:
	explicit LgAwbScd(const LgAwbScdConfiguration &config)
		: config_(config)
	{
	}

	LgAwbScdResult apply(LgAwbGainTarget &target, const LgAwbHistory &history,
			     const LgAwbGrayReferences &references, LgAwbPoint gray,
			     const LgAwbScdControls &controls) const
	{
		if (controls.grayCct >= 4301 && controls.grayCct <= 5499)
			return { LgAwbScdStatus::GrayCctRange, std::nullopt };
		if (controls.lux < config_.lux[0] || controls.lux > config_.lux[1] || controls.flashState)
			return { LgAwbScdStatus::LuxOrFlash, std::nullopt };
		if (controls.flatMetric < config_.minimumFlatMetric)
			return { LgAwbScdStatus::FlatMetric, std::nullopt };
		if (controls.faceCount)
			return { LgAwbScdStatus::Faces, std::nullopt };
		if (history.size(LgAwbHistoryKind::Initial) <= 2)
			return { LgAwbScdStatus::HistoryCount, std::nullopt };
		if (controls.flatMetric >= 1 && !controls.aeSettled)
			return { LgAwbScdStatus::AeUnsettled, std::nullopt };
		if (controls.usecase != 0 && controls.usecase != 2 && controls.usecase != 4)
			return { LgAwbScdStatus::Usecase, std::nullopt };
		if (controls.grayCct < 3000)
			return { LgAwbScdStatus::LowGrayCct, std::nullopt };
		auto sample = *history.lookup(LgAwbHistoryKind::Initial);
		if (sample.illuminant != 2)
			return { LgAwbScdStatus::HistoryIlluminant, sample.illuminant };
		if (controls.grayIlluminant == 2) {
			auto first = references.points[2], last = references.points[3], extra = references.points[6];
			float dx = last.x - first.x;
			float slope = (last.y - first.y) / dx;
			float intercept = (lgAwbProduct(first.y, last.x) - lgAwbProduct(first.x, last.y)) / dx;
			float floor = lgAwbProduct(extra.y - (lgAwbProduct(extra.x, slope) + intercept), 0.5f);
			float distance = gray.y - (lgAwbProduct(gray.x, slope) + intercept);
			if (!(gray.x > first.x) || !(gray.y > first.y) || distance <= floor || distance <= 0 || floor <= 0)
				return { LgAwbScdStatus::GrayGeometry, sample.illuminant };
		}
		if (LgAwbGain::invalid(sample.rgb))
			return { LgAwbScdStatus::InvalidHistoryGain, sample.illuminant };
		lgAwbBlendGain(target, sample.rgb, sample.cct, config_.historyWeight);
		target.rgb[0] = lgAwbProduct(target.rgb[0], config_.coefficients.red);
		target.rgb[2] = lgAwbProduct(target.rgb[2], config_.coefficients.blue);
		target.source = LgAwbGainSource::Scd;
		return { LgAwbScdStatus::Applied, sample.illuminant };
	}

private:
	LgAwbScdConfiguration config_;
};

} /* namespace libcamera::qcom */
