/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "lg_awb_cadence.h"
#include "lg_awb_dnn.h"
#include "lg_awb_dnn_tuning.h"
#include "lg_awb_exceptions.h"
#include "lg_awb_face.h"
#include "lg_awb_gray_core.h"

namespace libcamera::qcom {

struct LgAwbPipelineConfiguration {
	LgAwbGrayCoreConfiguration gray;
	LgAwbHistoryConfiguration history;
	LgAwbGainConfiguration gain;
	LgAwbOheConfiguration ohe;
	LgAwbDtbConfiguration dtb;
	LgAwbScdConfiguration scd;
	LgAwbFoeConfiguration foe;
	LgAwbFwbConfiguration fwb;
	std::array<int16_t, 4> periods;
	unsigned int minimumGrayCount;
};

struct LgAwbPipelineControls {
	int lux;
	unsigned int minimumGrayCount, flashState, led, cameraId, fps, mode, usecase;
	bool aeSettled, fastRequest, afRequest, dtbBlocked, outdoor, flashOn, forceSkip;
	float flatMetric;
	uint32_t frameCount = 0;
	uint32_t imageWidth = 0, imageHeight = 0;
	const LgAwbFaceInput *faces = nullptr;
	size_t faceCount = 0;
	std::optional<std::array<float, 4>> iqm = std::nullopt;
};

struct LgAwbPipelineResult {
	LgAwbCadenceResult cadence;
	LgAwbRgb rgb{};
	LgAwbGainTarget target;
	LgAwbConvergenceResult filtered{};
	uint32_t grayValid = 0, dtbGrayValid = 0;
	unsigned int dtbSelection = 20;
	float latestGrayX = 0, oheWeight = 0, foeWeight = 0, fwbWeight = 0;
	LgAwbScdStatus scdStatus = LgAwbScdStatus::InvalidHistoryGain;
	LgAwbFaceResult faceResult{};
	uint32_t activeFaces = 0;
};

class LgAwbPipeline
{
public:
	LgAwbPipeline(const LgAwbPipelineConfiguration &config,
		      const LgAwbWhiteBalanceCalibration &calibration = {},
		      const std::optional<std::array<LgAwbDnnPolicy, 2>> &policies = std::nullopt)
		: cadence_(config.periods), gray_(config.gray, calibration), history_(config.history), gain_(config.gain),
		  convergence_(config.gain.filterFactors), ohe_(config.ohe), dtb_(config.dtb),
		  scd_(config.scd), foe_(config.foe), fwb_(config.fwb), fwbConfig_(config.fwb)
	{
		if (policies)
			dnn_.emplace(*policies, config.gain.limits);
	}

	void reset()
	{
		cadence_.reset();
		gray_.reset();
		history_.reset();
		target_.reset();
		convergence_.reset();
		ohe_.reset();
		dtb_.reset();
		foe_.reset();
		fwb_.reset();
		faceTracker_.reset();
		if (dnn_)
			dnn_->reset();
		offsets_ = {};
		grayResult_ = {};
		faceResult_ = {};
		result_ = {};
	}

	const LgAwbPipelineResult &process(const std::array<LgAwbRgb, 3072> &rgb,
					 const LgAwbPipelineControls &controls)
	{
		result_.cadence = cadence_.update({ controls.fps, controls.cameraId, controls.mode,
			controls.flashState, controls.lux, controls.forceSkip });
		LgAwbGrayFrameControls frameControls{ controls.lux, controls.flashState, controls.led,
			controls.minimumGrayCount, controls.outdoor, controls.flashOn, result_.cadence.startup };
		faceTracker_.update(controls.faces, controls.faceCount, controls.imageWidth, controls.imageHeight);
		if (!result_.cadence.skipped) {
			dtb_.reset();
			offsets_ = gain_.offsets(frameControls.led == 3, frameControls.lux);
			faceResult_ = {};
			grayResult_ = gray_.process(rgb, frameControls,
						    faceTracker_.data(), faceTracker_.activeCount(),
						    fwbConfig_, &faceResult_);
			result_.dtbGrayValid = grayResult_.grayValid;
			if (grayResult_.grayValid)
				result_.latestGrayX = result_.cadence.startup ? 0 : grayResult_.gray.colour.x;
		}
		result_.grayValid = result_.cadence.skipped ? 0 : grayResult_.grayValid;
		uint32_t beforeTarget = result_.grayValid;
		result_.target = target_.select(gray_.colour(), history_, grayResult_.gray.colour,
			grayResult_.gray.cct, result_.grayValid, result_.cadence.skipped, frameControls.flashState);
		if (beforeTarget && !result_.grayValid)
			result_.dtbGrayValid = 0;
		result_.target.rgb = gain_.apply(result_.target.rgb, result_.target.cct,
			offsets_);
		ohe_.apply(result_.target, gray_.colour(), frameControls.lux, grayResult_.grayCount);
		dtb_.apply(result_.target, gray_.colour(), gray_.frame().references,
			gray_.frame().regionCounters.dtb, frameControls.lux, gray_.frame().validFraction,
			result_.latestGrayX, result_.dtbGrayValid, controls.dtbBlocked);
		result_.scdStatus = scd_.apply(result_.target, history_, gray_.frame().references,
			{ grayResult_.gray.colour.x, grayResult_.gray.colour.y },
			{ frameControls.lux, frameControls.flashState, faceTracker_.activeCount(), controls.usecase,
			  grayResult_.gray.cct, grayResult_.gray.illuminant, controls.aeSettled,
			  controls.flatMetric }).status;
		foe_.apply(result_.target, gray_.colour(), { frameControls.lux, frameControls.led,
			frameControls.outdoor, frameControls.flashOn });
		fwb_.apply(result_.target, faceResult_, controls.frameCount);
		if (dnn_ && controls.iqm)
			dnn_->apply(result_.target, controls.iqm, frameControls.lux, result_.cadence.startup, frameControls.flashState);
		std::optional<LgAwbGainTiming> timing = (dnn_ && controls.iqm) ? std::optional(dnn_->timing()) : std::nullopt;
		result_.filtered = convergence_.update(result_.target.rgb, result_.target.cct,
			{ static_cast<unsigned int>(result_.target.source), 1, frameControls.flashState,
			  controls.fastRequest, result_.cadence.startup, controls.afRequest, timing }, gray_.colour());
		result_.rgb = gain_.limit(result_.filtered.rgb);
		unsigned int source = static_cast<unsigned int>(result_.target.source);
		if (source <= 9 && source != 2 && source != 3 &&
		    (frameControls.flashState == 0 || frameControls.flashState == 5))
			history_.update(result_.rgb, result_.filtered.cct,
				{ result_.cadence.startup, static_cast<bool>(result_.grayValid), controls.aeSettled,
				  frameControls.flashState, controls.flatMetric });
		result_.dtbSelection = dtb_.selection();
		result_.oheWeight = ohe_.weight();
		result_.foeWeight = foe_.weight();
		result_.fwbWeight = fwb_.weight();
		result_.faceResult = faceResult_;
		result_.activeFaces = faceTracker_.activeCount();
		return result_;
	}

	const LgAwbHistory &history() const { return history_; }
	const LgAwbGrayCore &grayCore() const { return gray_; }
	const LgAwbGainFilterState &filterHistory() const { return convergence_.history(); }
	const LgAwbFaceTracker &faceTracker() const { return faceTracker_; }
	const LgAwbFaceResult &faceResult() const { return faceResult_; }
	const LgAwbFwb &fwb() const { return fwb_; }
	const std::optional<LgAwbDnn> &dnn() const { return dnn_; }

private:
	LgAwbCadence cadence_;
	LgAwbGrayCore gray_;
	LgAwbHistory history_;
	LgAwbGain gain_;
	LgAwbTarget target_;
	LgAwbConvergence convergence_;
	LgAwbOhe ohe_;
	LgAwbDtb dtb_;
	LgAwbScd scd_;
	LgAwbFoe foe_;
	LgAwbFwb fwb_;
	LgAwbFwbConfiguration fwbConfig_;
	std::optional<LgAwbDnn> dnn_;
	LgAwbFaceTracker faceTracker_;
	LgAwbGainOffsets offsets_{};
	LgAwbGrayResult grayResult_;
	LgAwbFaceResult faceResult_{};
	LgAwbPipelineResult result_;
};

} /* namespace libcamera::qcom */
