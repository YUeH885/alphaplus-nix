/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cstdint>

#include "lg_awb_colour.h"
#include "lg_awb_face.h"
#include "lg_awb_gray_geometry.h"
#include "lg_awb_regions.h"

namespace libcamera::qcom {

struct LgAwbPreprocessConfiguration {
	LgAwbColourConfiguration colour;
	LgAwbStatisticsConfiguration statistics;
	LgAwbGrayConfiguration geometry;
	LgAwbRegionConfiguration regions;
};

struct LgAwbPreparedFrame {
	std::array<LgAwbGraySample, 3072> samples{};
	std::array<uint16_t, 3072> rncLabels{};
	LgAwbScreenCounters screenCounters{};
	LgAwbCategoryCounts categoryCounts{};
	LgAwbRegionCounters regionCounters{};
	float validFraction = 0;
	LgAwbGrayReferences references{};
};

class LgAwbPreprocess
{
public:
	explicit LgAwbPreprocess(const LgAwbPreprocessConfiguration &config,
				 const LgAwbWhiteBalanceCalibration &calibration = {})
		: colour_(config.colour, calibration), statistics_(config.statistics),
		  geometry_(config.geometry), regions_(config.regions)
	{
	}

	void prepare(const std::array<LgAwbRgb, 3072> &rgb, int lux, LgAwbPreparedFrame &frame,
		     bool widen4000KBelow = false,
		     const LgAwbFaceBox *faceBoxes = nullptr, uint32_t faceCount = 0,
		     const LgAwbFwbConfiguration &fwbConfig = {},
		     LgAwbFaceResult *faceResult = nullptr)
	{
		colour_.setLux(lux);
		regions_.setLux(lux);
		frame.references = geometry_.references(lux, widen4000KBelow);
		LgAwbGrayClassifier classifier(frame.references);
		frame.screenCounters = {};
		frame.categoryCounts = {};
		for (unsigned int i = 0; i < rgb.size(); i++) {
			auto &sample = frame.samples[i];
			frame.rncLabels[i] = 20;
			sample.decision.valid = sample.decision.weightGroup = sample.decision.category = 0;
			if (rgb[i][0] <= 0 || rgb[i][1] <= 0 || rgb[i][2] <= 0) {
				sample.colour = {};
			} else {
				sample.colour = colour_.fromRgb({ rgb[i][0] / rgb[i][1], rgb[i][2] / rgb[i][1] });
				sample.luma = (lgAwbProduct(rgb[i][0], 0.299f) + lgAwbProduct(rgb[i][1], 0.587f)) +
					lgAwbProduct(rgb[i][2], 0.114f);
			}
			sample.valid = statistics_.screen(sample.colour, rgb[i], frame.screenCounters);
			if (sample.valid) {
				auto indices = classifier.nearestReferences({ sample.colour.x, sample.colour.y });
				sample.decision.nearest = indices[0];
				sample.decision.additionalNearest = indices[1];
				frame.rncLabels[i] = regions_.classify(sample);
			}
		}
		if (faceCount > 0 && faceBoxes && faceResult)
			*faceResult = lgAwbCheckFaceStat(rgb, frame.samples, faceBoxes, faceCount, fwbConfig, colour_.nominalRgb()[2]);
		frame.screenCounters[0] += regions_.counters().rejected;
		frame.validFraction = static_cast<float>(3072 - frame.screenCounters[0] -
			frame.screenCounters[1] - frame.screenCounters[2]) / 3072.0f;
		for (unsigned int i = 0; i < frame.samples.size(); i++) {
			auto &sample = frame.samples[i];
			if (!sample.valid)
				continue;
			bool shifted = regions_.shift(sample, frame.rncLabels[i]);
			LgAwbPoint point{ sample.colour.x, sample.colour.y };
			if (shifted)
				sample.decision = classifier.classify(point);
			else
				sample.decision = classifier.classify(point,
					{ sample.decision.nearest, sample.decision.additionalNearest });
			frame.categoryCounts[sample.decision.category]++;
		}
		frame.regionCounters = regions_.counters();
	}

	const LgAwbColour &colour() const { return colour_; }

private:
	LgAwbColour colour_;
	LgAwbStatistics statistics_;
	LgAwbGrayGeometry geometry_;
	LgAwbExceptionRegions regions_;
};

} /* namespace libcamera::qcom */
