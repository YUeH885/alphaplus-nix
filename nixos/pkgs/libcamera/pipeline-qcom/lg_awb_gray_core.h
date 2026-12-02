/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include "lg_awb_preprocess.h"

namespace libcamera::qcom {

struct LgAwbGrayCoreConfiguration {
	LgAwbPreprocessConfiguration preprocess;
	LgAwbSceneWeightConfiguration sceneWeights;
	LgAwbSceneReweightConfiguration reweight;
};

struct LgAwbGrayFrameControls {
	int lux;
	unsigned int flashState, led, minimumGrayCount;
	bool outdoor, flashOn, widen4000KBelow;
};

class LgAwbGrayCore
{
public:
	explicit LgAwbGrayCore(const LgAwbGrayCoreConfiguration &config,
			       const LgAwbWhiteBalanceCalibration &calibration = {})
		: preprocess_(config.preprocess, calibration), lookup_(config.preprocess.statistics),
		  adjustment_(config.sceneWeights), aggregate_(config.reweight)
	{
	}

	void reset()
	{
		frame_ = {};
		result_ = {};
		factors_ = { 10, 10, 10 };
		boost_ = 0;
		weights_ = {};
	}

	const LgAwbGrayResult &process(const std::array<LgAwbRgb, 3072> &rgb,
				     const LgAwbGrayFrameControls &controls,
				     const LgAwbFaceBox *faceBoxes = nullptr,
				     uint32_t faceCount = 0,
				     const LgAwbFwbConfiguration &fwbConfig = {},
				     LgAwbFaceResult *faceResult = nullptr)
	{
		preprocess_.prepare(rgb, controls.lux, frame_, controls.widen4000KBelow,
				    faceBoxes, faceCount, fwbConfig, faceResult);
		weights_ = lookup_.weights(controls.lux);
		adjustment_.reduce(weights_, controls.lux, controls.flashState, frame_.categoryCounts, factors_);
		boost_ = adjustment_.boost(weights_, controls.lux, controls.outdoor, controls.flashOn, controls.led);
		aggregate_.update(frame_.samples, weights_, frame_.categoryCounts, controls.lux, controls.flashState,
			controls.minimumGrayCount, frame_.references.points, result_);
		return result_;
	}

	const LgAwbPreparedFrame &frame() const { return frame_; }
	const LgAwbRegionWeights &weights() const { return weights_; }
	const std::array<float, 3> &factors() const { return factors_; }
	float boost() const { return boost_; }

	const LgAwbColour &colour() const { return preprocess_.colour(); }

private:
	LgAwbPreprocess preprocess_;
	LgAwbStatistics lookup_;
	LgAwbSceneWeights adjustment_;
	LgAwbGrayAggregate aggregate_;
	LgAwbPreparedFrame frame_;
	LgAwbGrayResult result_;
	LgAwbRegionWeights weights_{};
	std::array<float, 3> factors_{ 10, 10, 10 };
	float boost_ = 0;
};

} /* namespace libcamera::qcom */
