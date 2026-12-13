/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include "qcom_internal.h"

namespace libcamera {

void QcomCameraData::setIfeWb(double gainR, double gainG, double gainB)
{
	awbGainR_ = gainR;
	awbGainG_ = gainG;
	awbGainB_ = gainB;
}

void QcomCameraData::resetAwb()
{
	if (lgFlat_) {
		lgFlat_->reset();
		awbFlatMetric_ = 0;
	}
	resetAwbProcessing();
}

void QcomCameraData::resetAwbProcessing()
{
	awbFrame_ = 0;
	awbLocked_ = false;
	fc4Generation_++;
	if (fc4Engine_)
		fc4Engine_->reset(sensorModel_, fc4Generation_);
	fc4StableCount_ = 0;
	fc4RefLuma_.reset();
	fc4RefBgRatio_.reset();
	latestIqm_ = std::nullopt;
	latestFilteredOutdoorProb_ = 0.0f;
	aeTargetLuma_.reset();
	aeMotion_.reset();
	lastIqmSequence_ = 0;
	if (lgAwb_) {
		lgAwb_->reset();
		lgBg_ = {};
		lgFaces_.clear();
		reportedFaceScore_ = 0;
		if (awbEnabled_ && awbMode_ == controls::AwbModeAuto) {
			setIfeWb(awbInitialGains_[0], awbInitialGains_[1], awbInitialGains_[2]);
			colourTemperature_ = awbInitialCct_;
			interpolateCcm(profile_, colourTemperature_, ccmQ7_);
		}
	}
	if (qtiAwb_) {
		qtiAwb_->reset();
		faceRect_.reset();
		reportedFaceScore_ = 0;
		if (awbEnabled_ && awbMode_ == controls::AwbModeAuto) {
			auto initial = profile_.awbConfiguration().initial;
			auto gains = qtiAwb_->initialGains();
			setIfeWb(gains[0], gains[1], gains[2]);
			colourTemperature_ = initial.cct;
			interpolateCcm(profile_, initial.cct, ccmQ7_);
		}
	}
	if (awbEnabled_) {
		if (auto preset = awbModePresetCct(awbMode_)) {
			applyAwbTemperature(*preset);
			awbLocked_ = true;
		}
	}
}

void QcomCameraData::applyAwbTemperature(int32_t cct)
{
	cct = std::clamp(cct, 1500, 12000);
	if (qtiAwb_) {
		auto manualGains = qtiAwb_->manualGains(cct);
		setManualAwb(manualGains[0], manualGains[1], cct);
	} else if (lgAwb_) {
		const auto &colour = lgAwb_->grayCore().colour();
		auto ratios = lgAwbRatiosForTemperature(colour, cct);
		if (ratios.red > 0.0f && ratios.blue > 0.0f)
			setManualAwb(1.0 / ratios.red, 1.0 / ratios.blue, cct);
	}
}

float QcomCameraData::estimateLux() const
{
	if (!luxIndex_)
		return 0.0f;

	/* Convert QTI inverse log lux index using each lens f-number at ISO 50 base. */
	constexpr double kCalibrationConstant = 250.0;
	constexpr double kBaseIso = 50.0;
	const double minTotalSec = profileTotalExposure(profile_.aeExposureKnees[0]) * 1e-9;
	if (minTotalSec <= 0.0)
		return 0.0f;
	const double luxAtZero = kCalibrationConstant * profile_.fNumber * profile_.fNumber /
				 (kBaseIso * minTotalSec);
	const double lux = luxAtZero * std::pow(10.0, -(*luxIndex_) / profile_.aeLuxLogScale);
	return static_cast<float>(std::clamp(lux, 0.0, 1e6));
}

int32_t QcomCameraData::activeFlickerPeriod() const
{
	if (flickerMode_ == controls::AeFlickerModeManual)
		return flickerPeriod_;
	if (flickerMode_ == controls::AeFlickerModeAuto)
		return flickerDetected_;
	return 0;
}

void QcomCameraData::setManualAwb(double gainR, double gainB, std::optional<int32_t> cct)
{
	awbGainR_ = std::clamp(gainR, 0.25, 8.0);
	awbGainG_ = 1.0;
	awbGainB_ = std::clamp(gainB, 0.25, 8.0);
	if (cct)
		colourTemperature_ = *cct;
	else if (qtiAwb_)
		colourTemperature_ = qtiAwb_->colourTemperature({ 1.0f / static_cast<float>(awbGainR_),
							       1.0f / static_cast<float>(awbGainB_) });
	else {
		colourTemperature_ = lgAwbManualColourTemperature(lgAwb_->grayCore().colour(),
			{ 1.0f / static_cast<float>(awbGainR_), 1.0f / static_cast<float>(awbGainB_) });
	}
	interpolateCcm(profile_, colourTemperature_, ccmQ7_);
	setIfeWb(awbGainR_, 1.0, awbGainB_);
	syncLsc(false);
}


void QcomCameraData::refreshAfModel()
{
	if (!accelerometer_)
		return;
	const auto sample = accelerometer_->sample();
	afModel_->setAcceleration(sample[0], sample[1], sample[2]);
	LOG(QcomPipeline, Debug) << "AF acceleration " << sample[0] << " "
				 << sample[1] << " " << sample[2]
				 << " offset " << afModel_->gravityOffset()
				 << " bounds " << afModel_->nearPosition()
				 << " " << afModel_->farPosition();
}

bool QcomCameraData::trackAfGravity()
{
	if (!accelerometer_ || afPaused_ || afState_ != controls::AfStateFocused)
		return false;
	LgAfModel updated = *afModel_;
	const auto sample = accelerometer_->sample();
	updated.setAcceleration(sample[0], sample[1], sample[2]);
	int delta = updated.gravityOffset() - afModel_->gravityOffset();
	if (std::abs(delta) < afModel_->gravityTrackingThreshold())
		return false;
	*afModel_ = updated;
	int ret = setLensPosition(afPosition_ + 2 * delta);
	if (ret) {
		afState_ = controls::AfStateFailed;
		LOG(QcomPipeline, Error) << "AF gravity move failed: " << ret;
	} else {
		afStep_ = afModel_->afCodeToStep(afPosition_);
		afBestStep_ = afStep_;
		afOriginalPosition_ = std::clamp(afOriginalPosition_ + 2 * delta,
						 afModel_->codeMin(), afModel_->codeMax());
		afSceneChange_.reset();
		LOG(QcomPipeline, Debug) << "AF gravity tracked " << delta
					 << " P at code " << afPosition_;
	}
	return true;
}

int QcomCameraData::setLensPosition(int position)
{
	if (!lens_ || !afModel_)
		return -ENODEV;

	position = std::clamp(position, afModel_->codeMin(), afModel_->codeMax());
	int ret = lens_->setFocusPosition(position);
	if (!ret) {
		afPosition_ = position;
		lensSetTimestamp_ = monotonicNs();
		LOG(QcomPipeline, Debug) << "AF lens code " << position
					 << " step " << afModel_->afCodeToStep(position);
	}
	return ret;
}

int QcomCameraData::startAfMove(int step)
{
	afStep_ = step;
	int ret = setLensPosition(afModel_->afStepToCode(step));
	if (ret) {
		afState_ = controls::AfStateFailed;
		afStage_ = AfStage::Idle;
		if (afDeferredPause_) {
			afPaused_ = true;
			afDeferredPause_ = false;
			afPauseState_ = controls::AfPauseStatePaused;
		}
		LOG(QcomPipeline, Error) << "AF lens move failed: " << ret;
	}
	return ret;
}

double QcomCameraData::lensPosition() const
{
	return afModel_->lensPositionFromCode(afPosition_);
}

int QcomCameraData::lensPositionToCode(double position) const
{
	return afModel_->lensPositionToCode(position);
}

uint64_t QcomCameraData::lensReadyTimestamp() const
{
	/* Exclude exposures and readout that overlap the lens movement. */
	uint64_t exposureNs = std::llround(exposureMax_ * lineDurationNs_);
	uint64_t settleNs = std::max(kAfSettleNs,
				     kAfSettleFrames * frameDurationNs_);
	return lensSetTimestamp_ + settleNs + frameDurationNs_ + exposureNs;
}

void QcomCameraData::fetchStats()
{
	struct qcom_camss_stats request = {};
	request.version = QCOM_CAMSS_STATS_VERSION;
	request.awb_bg = reinterpret_cast<uintptr_t>(awb_.data());
	request.bhist = reinterpret_cast<uintptr_t>(hist_.data());
	request.bf = reinterpret_cast<uintptr_t>(bf_.data());

	if (video_->ioctl(VIDIOC_QCOM_CAMSS_GET_STATS, &request) < 0)
		return;

	if (request.sequence == lastStatsSequence_)
		return;

	lastStatsSequence_ = request.sequence;
	statsTimestamp_ = request.timestamp;
	if (lgFlat_) {
		std::array<uint32_t, 1024> histogram;
		std::copy_n(hist_.begin(), histogram.size(), histogram.begin());
		awbFlatMetric_ = lgFlat_->update(request.sequence, histogram);
	}
	if (!(request.flags & QCOM_CAMSS_STATS_SENSOR_CONTROLS)) {
		LOG(QcomPipeline, Debug) << "Statistics sensor controls are not known";
		return;
	}
	aecLuma_ = measuredLuma();

	bool aeSettled = !aeEnabled() || aeLocked_;
	if (aecLuma_) {
		uint32_t sequence = qcom::inputSequence(request.sequence);
		double exposure = request.exposure_lines * lineDurationNs_;
		double gain = gainFromCode(profile_, request.analogue_gain);
		float appliedIndex = aeExposureIndex(profile_, exposure * gain);
		double lux = aeLuxIndex(profile_, appliedIndex, *aecLuma_);
		luxIndex_ = luxIndex_ ? *luxIndex_ * profile_.aeLuxFilterFactor +
				       lux * (1.0 - profile_.aeLuxFilterFactor) : lux;
		if (flickerMode_ == controls::AeFlickerModeAuto && sensorHeight_ > 0) {
			const double rowDurationNs =
				(static_cast<double>(sensorHeight_) / QCOM_CAMSS_AWB_BG_V_NUM) *
				lineDurationNs_;
			flickerDetected_ = flickerDetector_.update(
				awb_.data(), request.timestamp, rowDurationNs, exposure);
		}
		if (aeEnabled())
			aeSettled = updateAe(sequence, *aecLuma_, appliedIndex, gain);
		syncAbf(false);
	}
	aeSettled_ = aeSettled;
	if (awbEnabled_ && awbMode_ == controls::AwbModeAuto)
		updateAwb(aeSettled);
	if (afEnabled_)
		updateAf(request.timestamp, aeSettled);
	int ret = recordFrameState();
	if (ret)
		LOG(QcomPipeline, Error) << "Failed to record frame state: " << ret;
}

std::optional<double> QcomCameraData::meteringLuma(bool applyWeights) const
{
	double sum = 0.0;
	double weights = 0.0;

	for (unsigned int y = 0; y < 16; y++) {
		double rowStart = y * (QCOM_CAMSS_AWB_BG_V_NUM / 16.0);
		double rowEnd = (y + 1) * (QCOM_CAMSS_AWB_BG_V_NUM / 16.0);

		for (unsigned int row = static_cast<unsigned int>(rowStart);
		     row < std::min<unsigned int>(static_cast<unsigned int>(rowEnd) + 1,
						  QCOM_CAMSS_AWB_BG_V_NUM); row++) {
			double overlap = std::min(rowEnd, row + 1.0) -
					 std::max(rowStart, static_cast<double>(row));
			if (overlap <= 0.0)
				continue;

			for (unsigned int x = 0; x < 16; x++) {
				uint64_t sums[4] = {};
				uint64_t counts[4] = {};

				for (unsigned int column = x * (QCOM_CAMSS_AWB_BG_H_NUM / 16);
				     column < (x + 1) * (QCOM_CAMSS_AWB_BG_H_NUM / 16); column++) {
					unsigned int index = row * QCOM_CAMSS_AWB_BG_H_NUM + column;
					const uint32_t *region = &awb_[index *
						(QCOM_CAMSS_AWB_BG_REGION_SIZE / sizeof(uint32_t))];

					for (unsigned int c = 0; c < 4; c++) {
						sums[c] += region[c] & 0x3fffffff;
						counts[c] += (region[4 + c / 2] >>
							      (16 * (c % 2))) & 0xffff;
					}
				}

				auto luma = aeRegionLuma(profile_, sums, counts);
				if (!luma)
					continue;
				if (applyWeights)
					currentZoneLuma_[y * 16 + x] = static_cast<float>(*luma);
				double weight = overlap *
					(applyWeights ? profile_.aeMetering[y][x] : 1.0);
				sum += *luma * weight;
				weights += weight;
			}
		}
	}

	if (weights > 0.0)
		return sum / weights;

	return std::nullopt;
}

std::optional<double> QcomCameraData::measuredLuma() const
{
	auto metered = meteringLuma(true);
	auto global = meteringLuma(false);
	if (!metered || !global)
		return std::nullopt;

	uint64_t histWeighted = 0;
	uint64_t histTotal = 0;
	for (unsigned int i = 0; i < hist_.size(); i++) {
		histWeighted += static_cast<uint64_t>(bhistBinValue12(i)) * hist_[i];
		histTotal += hist_[i];
	}
	if (!histTotal)
		return std::nullopt;

	/* Convert the 12-bit BHIST level to the AE 10-bit domain. */
	double histMean = static_cast<double>(histWeighted) / (4.0 * histTotal);
	return *global > 0.0 ? histMean * *metered / *global : histMean;
}

QcomCameraData::AeLimits QcomCameraData::aeLimits() const
{
	const double exposure = std::clamp(aeExposure_, static_cast<double>(exposureMin_),
					   static_cast<double>(exposureMax_)) * lineDurationNs_;
	return {
		autoExposure_ ? exposureMin_ * lineDurationNs_ : exposure,
		autoExposure_ ? exposureMax_ * lineDurationNs_ : exposure,
		autoGain_ ? gainMin_ : aeGain_,
		autoGain_ ? gainMax_ : aeGain_,
	};
}

std::pair<double, double> QcomCameraData::allocateExposure(double energy, const AeLimits &limits) const
{
	double gain, exposure;
	aeAllocateExposure(profile_, energy, gain, exposure);
	gain = std::clamp(gain, limits.minGain, limits.maxGain);
	exposure = std::clamp(energy / gain, limits.minExposure, limits.maxExposure);
	gain = std::clamp(energy / exposure, limits.minGain, limits.maxGain);
	return { exposure, gain };
}

bool QcomCameraData::updateAe(uint32_t sequence, double luma, float appliedIndex, double appliedGain)
{
	float luxTarget = aeTargetForLux(profile_, *luxIndex_);
	float reference = luma / kAeTargetScale;
	float histogramTarget = histogramTarget_.process(
		*profile_.aeHistogram, std::span<const uint32_t, 1024>(hist_.data(), hist_.size()),
		*luxIndex_, reference, luxTarget);
	aeTargetLuma_ = histogramTarget;
	double target = histogramTarget * kAeTargetScale;

	LOG(QcomPipeline, Debug) << std::setprecision(9)
				 << "AE histogram frame " << sequence
				 << " lux " << static_cast<float>(*luxIndex_)
				 << " reference " << reference << " base " << luxTarget
				 << " target " << histogramTarget;

	double ratio = target / std::max(luma, profile_.aeLuxLumaMinimum8 * kAeTargetScale);
	float targetIndex = appliedIndex + profile_.aeLuxLogScale * std::log10(ratio);
	float evOffset = aeEvOffset(aeEvStep_, profile_.aeLuxLogScale);
	targetIndex += evOffset;
	int32_t previousExposure = std::lround(aeExposure_);
	int32_t previousGain = gainToCode(profile_, aeGain_);
	double requested = previousExposure * lineDurationNs_ *
		gainFromCode(profile_, previousGain);
	float currentIndex = aeExposureIndex(profile_, requested);
	const AeLimits limits = aeLimits();
	const double minimumEnergy = limits.minExposure * limits.minGain;
	const double maximumEnergy = limits.maxExposure * limits.maxGain;
	float minimumIndex = aeExposureIndex(profile_, minimumEnergy);
	float maximumIndex = aeExposureIndex(profile_, maximumEnergy);
	if (aeLocked_) {
		float evDelta = aeEvOffset(aeEvStep_, profile_.aeLuxLogScale) -
				aeEvOffset(lockedEvStep_, profile_.aeLuxLogScale);
		float activeIndex = std::clamp(lockedIndex_ + evDelta, minimumIndex, maximumIndex);
		LOG(QcomPipeline, Debug) << std::setprecision(9)
			<< "AE locked frame " << sequence << " baseline " << lockedIndex_
			<< " locked EV " << aeEvValue(lockedEvStep_) << " current EV " << aeEvValue(aeEvStep_)
			<< " offset " << evDelta << " active " << activeIndex;

		double corrected = aeExposureForIndex(profile_, activeIndex);
		if (activeIndex == minimumIndex)
			corrected = minimumEnergy;
		else if (activeIndex == maximumIndex)
			corrected = maximumEnergy;
		const auto [exposure, gain] = allocateExposure(corrected, limits);
		aeExposure_ = exposure / lineDurationNs_;
		aeGain_ = gain;

		LOG(QcomPipeline, Debug) << "AE locked luma " << luma << " target " << target
					 << " index " << *luxIndex_ << " exposure "
					 << aeExposure_ << " gain " << aeGain_;
		return true;
	}
	uint32_t nextRequest;
	int ret = video_->ioctl(VIDIOC_QCOM_CAMSS_GET_REQUEST_SEQUENCE, &nextRequest);
	if (ret) {
		LOG(QcomPipeline, Error) << "AE request sequence query failed: " << ret;
		return false;
	}
	unsigned int latency = nextRequest - sequence;
	float aggressiveness = (preflashState_ == PreflashState::Settling)
			       ? 1.0f : static_cast<float>(profile_.aeAggressiveness);
	AeConvergenceTuning convergence{ static_cast<float>(profile_.aeUnitStep),
		static_cast<float>(profile_.aeToleranceSteps),
		aggressiveness };
	auto result = aeConvergeFast(convergence, currentIndex, appliedIndex, targetIndex,
				     minimumIndex, maximumIndex, latency);
	LOG(QcomPipeline, Debug) << std::setprecision(9)
		<< "AE convergence frame " << sequence << " current " << currentIndex
		<< " applied " << appliedIndex << " target " << targetIndex
		<< " bounds " << minimumIndex << " " << maximumIndex
		<< " latency " << latency << " output " << result.index
		<< " settled " << result.settled << " ev " << aeEvValue(aeEvStep_)
		<< " ev offset " << evOffset << " next request " << nextRequest;
	double corrected = aeExposureForIndex(profile_, result.index);
	/* Preserve exact control limits when their float indices are rounded. */
	if (result.index == minimumIndex)
		corrected = minimumEnergy;
	else if (result.index == maximumIndex)
		corrected = maximumEnergy;
	auto [allocatedExposure, allocatedGain] = allocateExposure(corrected, limits);

	/* Motion AEC Shutter Control:
	 * Restrict to IMX363 binned/viewfinder modes (modes 2/12) matching OEM 0xfb90 gating.
	 */
	bool isApplicableMode = isMotionApplicable(sensorModel_, inputSize_, profile_.nativeInputSize);
	if (isApplicableMode && autoExposure_ && autoGain_) {
		float bgGr[3072];
		uint32_t validRegions = 0;
		const uint32_t *awbData = awb_.data();
		constexpr float kScale14to8 = 64.0f; /* 1 << (14 - 8) normalization */
		for (size_t i = 0; i < 3072; ++i) {
			const uint32_t *region = awbData + i * 12;
			uint32_t grCount = region[5] & 0xffff;
			if (grCount > 0) {
				float grVal = static_cast<float>(region[2]) / (static_cast<float>(grCount) * kScale14to8);
				bgGr[i] = grVal;
				if (grVal > 0.0f)
					validRegions++;
			} else {
				bgGr[i] = 0.0f;
			}
		}

		/* Baseline AE exposure knee tables are tuned for fixed 60Hz (steps of 1/120s = 8333us).
		 * Motion frequency is bound to frequency 2 (60Hz) matching baseline AE allocation.
		 */
		const int32_t period = activeFlickerPeriod();
		const int frequency = period && period != 8333 ? 0 : kMotionFrequency;
		float curGain = static_cast<float>(appliedGain);
		float iqmOutdoor = latestFilteredOutdoorProb_;
		/* Standard single-exposure Bayer streaming has no secondary short exposure (slRatio = 0.0f).
		 * Threshold expansion is governed solely by histSceneFlag.
		 */
		float slRatio = 0.0f;

		aeMotion_.processMotionDetection(
			sequence, validRegions, 3072, curGain, slRatio, iqmOutdoor,
			bgGr, 64, 48, hist_.data(), hist_.size());
		LOG(QcomPipeline, Debug)
			<< "Motion SAD match: seq " << sequence
			<< " valid " << validRegions << " flag " << static_cast<int>(aeMotion_.motionFlagForExposure())
			<< " out_prob " << iqmOutdoor;

		if (aeMotion_.motionFlagForExposure() == 1) {
			MotionGainModel gainModel = MotionGainModel::SonyInverse512;
			if (profile_.gainModel == GainModel::Linear32)
				gainModel = MotionGainModel::Linear32;
			else if (profile_.gainModel == GainModel::SonyInverse1024)
				gainModel = MotionGainModel::SonyInverse1024;

			auto adj = computeMotionExposureAllocation(
				static_cast<uint64_t>(allocatedExposure), allocatedGain,
				gainMin_, gainMax_, exposureMin_, exposureMax_,
				lineDurationNs_, frequency, gainModel);

			if (adj.adjusted) {
				allocatedExposure = adj.allocatedExposureNs;
				allocatedGain = adj.allocatedGain;
				LOG(QcomPipeline, Debug)
					<< "Motion AE adjustment: frame " << sequence
					<< " expLines " << adj.expLines << " gain " << allocatedGain
					<< " energy " << adj.actualEnergy << " ratio " << adj.energyRatio;
			}
		}
	}

	aeExposure_ = allocatedExposure / lineDurationNs_;
	aeGain_ = allocatedGain;

	LOG(QcomPipeline, Debug) << "AE luma " << luma << " target " << target
				 << " index " << *luxIndex_ << " exposure "
				 << aeExposure_ << " gain " << aeGain_;

	bool aeSettled = result.settled;
	if (flashActive()) {
		if (preflashState_ == PreflashState::Idle && !flash_->isTorchOn()) {
			ambientZoneLuma_ = currentZoneLuma_;
			if (luxIndex_)
				ambientIndex_ = static_cast<float>(*luxIndex_);
		} else if (preflashState_ == PreflashState::EnterSkip) {
			if (--preflashSkipFrames_ <= 0)
				preflashState_ = PreflashState::Settling;
			aeSettled = false;
		} else if (preflashState_ == PreflashState::Settling) {
			preflashFrameCounter_++;
			if (result.settled)
				preflashSettledFrames_++;
			else
				preflashSettledFrames_ = 0;

			if (preflashSettledFrames_ >= 3 || preflashFrameCounter_ >= 12) {
				preflashState_ = PreflashState::Settled;
				flash_->setTorch(false);
				preflashIndex_ = result.index;
				preflashZoneLuma_ = currentZoneLuma_;
				auto flashRes = estimateSmartFlash(smartFlash_, profile_.aeLuxLogScale,
								   minimumIndex, maximumIndex,
								   ambientIndex_, preflashIndex_,
								   ambientZoneLuma_, preflashZoneLuma_,
								   profile_.aeMetering, static_cast<float>(target));
				mainFlashIndex_ = flashRes.targetIndex;
				flashInfluence_ = flashRes.flashInfluence;
				LOG(QcomPipeline, Debug) << "Flash precapture settled: ambient index "
							 << ambientIndex_ << " preflash index "
							 << preflashIndex_ << " main flash target index "
							 << mainFlashIndex_ << " influence " << flashInfluence_
							 << " lumaOff " << flashRes.lumaOff
							 << " lumaLow " << flashRes.lumaLow
							 << " lumaHigh " << flashRes.lumaHigh;
			}
			aeSettled = (preflashState_ == PreflashState::Settled);
		} else if (preflashState_ == PreflashState::Settled) {
			aeSettled = true;
		}
	}
	return aeSettled;
}

void QcomCameraData::updateAwb(bool aeSettled)
{
	if (qtiAwb_) {
		if (!luxIndex_)
			return;
		unsigned int width = (statsInputSize_.width / QtiAwbFront::Width) & ~1U;
		unsigned int height = (statsInputSize_.height / QtiAwbFront::Height) & ~1U;
		float lux = *luxIndex_;
		const QtiAwbFaceRectangle *face = faceRect_ ? &*faceRect_ : nullptr;
		auto result = qtiAwb_->process({ awb_.data(), 14, width * height, lux, 0, face });
		const auto &target = result.target.point;
		const auto &filtered = result.filtered.point;
		awbLocked_ = !result.filtered.startupActive && result.target.confidence > 0.0f &&
			     std::abs(filtered.rg - target.rg) < 0.01f * target.rg &&
			     std::abs(filtered.bg - target.bg) < 0.01f * target.bg;
		colourTemperature_ = result.cct;
		interpolateCcm(profile_, colourTemperature_, ccmQ7_);
		setIfeWb(result.gains[0], result.gains[1], result.gains[2]);
		syncLsc(false);
		if (result.faceFrame.detectedFrames && result.faceStatistics.count > 0)
			reportedFaceScore_ = static_cast<uint8_t>(
				std::clamp(std::round(result.faceResult.confidence * 100.0f), 0.0f, 100.0f));
		else
			reportedFaceScore_ = 0;
		LOG(QcomPipeline, Debug) << std::setprecision(9)
			<< "QTI AWB stats " << lastStatsSequence_ << " frame " << awbFrame_++
			<< " lux " << lux << " pixels " << width * height
			<< " skipped " << result.frameSkip.skipped << " remaining " << result.frameSkip.remaining
			<< " change " << result.frameSkip.change << " average " << result.frameSkip.average
			<< " admitted " << result.admitted << " detected " << result.mlcDetected
			<< " target " << result.target.point.rg << " " << result.target.point.bg
			<< " confidence " << result.target.confidence
			<< " filtered " << result.filtered.point.rg << " " << result.filtered.point.bg
			<< " gains " << result.gains[0] << " " << result.gains[1] << " " << result.gains[2]
			<< " cct " << result.cct;
		if (result.faceFrame.detectedFrames || result.faceFrame.speedRegistered)
			LOG(QcomPipeline, Debug)
				<< "QTI AWB face detected " << result.faceFrame.detectedFrames
				<< " absent " << result.faceFrame.absentFrames
				<< " stable " << result.faceFrame.stable
				<< " count " << result.faceStatistics.count
				<< " conf " << result.faceResult.confidence;
		return;
	}
	if (!luxIndex_)
		return;
	lgBg_.update(awb_.data(), 14, 0, LgAwbBgStatistics::Regions);
	float lux = *luxIndex_;
	int luxRounded = static_cast<int>(lux + 0.5f);
	unsigned int fps = std::lround(1e9 / frameDurationNs_);
	unsigned int flashState = 0;
	unsigned int led = 0;
	bool flashOn = false;
	if (flashActive()) {
		const bool strobeStatsFrame =
			lastStrobeSequence_ != UINT32_MAX &&
			lastStatsSequence_ != UINT32_MAX &&
			qcom::inputSequence(lastStatsSequence_) == lastStrobeSequence_;
		if (flash_->isStrobeActive() || strobeStatsFrame) {
			flashState = 3;
			led = 3;
			flashOn = true;
		} else if (flash_->isTorchOn()) {
			flashState = (preflashState_ == PreflashState::EnterSkip ||
				      preflashState_ == PreflashState::Settling) ? 2 : 1;
			led = 1;
			flashOn = true;
		}
	}

	float curLuma = static_cast<float>(aecLuma_.value_or(0.0) / kAeTargetScale);
	float tgtLuma = static_cast<float>(aeTargetLuma_.value_or(curLuma));
	float lumaTol = static_cast<float>(profile_.aeToleranceSteps);
	double sumR = 0.0, sumG = 0.0, sumB = 0.0;
	for (const auto &cell : lgBg_.rgb) {
		if (cell[1] > 1.0f) {
			sumR += cell[0];
			sumG += cell[1];
			sumB += cell[2];
		}
	}
	bool validBg = sumG > 1.0;
	float bgR = validBg ? static_cast<float>(sumR / sumG) : 0.0f;
	float bgB = validBg ? static_cast<float>(sumB / sumG) : 0.0f;

	/*
	 * Gate full FC4 throttling on settled AE + steady scene luma/chromaticity rather
	 * than exact AE step equality, which deadbands never reach and which starves
	 * rail-saturated low-light frames at 60/120 fps.
	 */
	if (!aeSettled) {
		fc4StableCount_ = 0;
	} else if (!fc4RefLuma_) {
		fc4StableCount_ = 1;
	} else {
		bool sameLuma = std::abs(curLuma - *fc4RefLuma_) <= lumaTol;
		bool sameColor = !validBg || !fc4RefBgRatio_ ||
				 (std::abs(bgR - (*fc4RefBgRatio_)[0]) <= 0.03f &&
				  std::abs(bgB - (*fc4RefBgRatio_)[1]) <= 0.03f);
		fc4StableCount_ = (sameLuma && sameColor) ? (fc4StableCount_ + 1) : 1;
	}

	if (fc4Engine_ && lgAwb_) {
		FC4Snapshot snap;
		snap.generation = fc4Generation_;
		snap.sensorName = sensorModel_;
		snap.statsSequence = lastStatsSequence_;
		snap.timestampNs = statsTimestamp_;
		snap.luxIndex = lux;
		snap.stableCount = fc4StableCount_;
		snap.currentLuma = curLuma;
		snap.targetLuma = tgtLuma;
		snap.bgRgb = lgBg_.rgb;
		snap.calibration = awbCalibration_;
		const uint32_t submittedStableCount = snap.stableCount;
		if (fc4Engine_->submitSnapshot(std::move(snap)) && submittedStableCount <= 30) {
			fc4RefLuma_ = curLuma;
			if (validBg)
				fc4RefBgRatio_ = std::array<float, 2>{ bgR, bgB };
		}

		auto res = fc4Engine_->popResult(sensorModel_, fc4Generation_);
		if (res) {
			latestIqm_ = res->iqmTuple;
			latestFilteredOutdoorProb_ = res->filteredOutdoorProb;
			lastIqmSequence_ = res->statsSequence;
			LOG(QcomPipeline, Debug)
				<< "IQM update: in_seq " << res->statsSequence
				<< " -> curr_seq " << lastStatsSequence_
				<< " (lag " << (lastStatsSequence_ - res->statsSequence) << " frames)"
				<< " lat " << res->durationMs << " ms"
				<< " stable_cnt " << fc4StableCount_
				<< " conf outdoor=" << res->iqmTuple[0] << " indoor=" << res->iqmTuple[1]
				<< " target R=" << res->iqmTuple[2] << " B=" << res->iqmTuple[3]
				<< " top1 cls " << res->topClass1 << " conf " << res->topConf1
				<< " finalCls " << res->finalClass;
		}
	}

	const auto &result = lgAwb_->process(lgBg_.rgb,
		{ luxRounded, awbMinimumGrayCount_, flashState, led, awbCameraId_, fps, 13, 0,
		  aeSettled, false, false, false, latestFilteredOutdoorProb_ >= 0.5f,
		  flashOn, false, awbFlatMetric_,
		  static_cast<uint32_t>(awbFrame_),
		  static_cast<uint32_t>(statsInputSize_.width),
		  static_cast<uint32_t>(statsInputSize_.height),
		  lgFaces_.data(), lgFaces_.size(),
		  latestIqm_ });
	if (latestIqm_) {
		LOG(QcomPipeline, Debug)
			<< "AWB DNN state: in_seq " << lastIqmSequence_
			<< " curr_seq " << lastStatsSequence_
			<< " source " << static_cast<int>(result.target.source)
			<< " target (" << result.target.rgb[0] << ", " << result.target.rgb[1] << ", " << result.target.rgb[2] << ")"
			<< " cct " << result.filtered.cct;
	}
	if (result.activeFaces > 0)
		reportedFaceScore_ = result.faceResult.valid ? 100 : 50;
	else
		reportedFaceScore_ = 0;
	if (result.filtered.cct > 0) {
		colourTemperature_ = result.filtered.cct;
		interpolateCcm(profile_, colourTemperature_, ccmQ7_);
		syncLsc(false);
	}
	/* The rear AWB filter reports state 2 once both gain ratios converge. */
	awbLocked_ = result.filtered.state == 2;
	setIfeWb(result.rgb[0], result.rgb[1], result.rgb[2]);
	LOG(QcomPipeline, Debug) << std::setprecision(9)
		<< "LG AWB stats " << lastStatsSequence_ << " frame " << awbFrame_++
		<< " lux " << lux << " rounded " << luxRounded << " fps " << fps
		<< " ae " << aeSettled << " flat " << awbFlatMetric_
		<< " startup " << result.cadence.startup << " skipped " << result.cadence.skipped
		<< " counter " << result.cadence.counter << " gray " << result.grayValid
		<< " FWB weight " << result.fwbWeight
		<< " source " << static_cast<unsigned int>(result.target.source)
		<< " target " << result.target.rgb[0] << " " << result.target.rgb[1] << " " << result.target.rgb[2]
		<< " gains " << result.rgb[0] << " " << result.rgb[1] << " " << result.rgb[2]
		<< " cct " << result.filtered.cct;

}

void QcomCameraData::syncBfRoi()
{
	if (statsInputSize_.width < 208 || statsInputSize_.height < 104) {
		activeBfRoi_ = {};
		updateAfWeights();
		return;
	}

	const uint16_t fullLeft = 64;
	const uint16_t fullTop = 32;
	const uint16_t fullWidth = static_cast<uint16_t>((statsInputSize_.width - 128) & ~1U);
	const uint16_t fullHeight = static_cast<uint16_t>((statsInputSize_.height - 64) & ~1U);

	auto mapAnalogRect = [this](Rectangle r) -> std::optional<Rectangle> {
		r = r.boundedTo(analogCrop_);
		if (!r.width || !r.height)
			return std::nullopt;
		r = r.transformedBetween(analogCrop_, Rectangle(statsInputSize_));
		if (!!(transform_ & Transform::HFlip))
			r.x = statsInputSize_.width - (r.x + r.width);
		if (!!(transform_ & Transform::VFlip))
			r.y = statsInputSize_.height - (r.y + r.height);
		return r;
	};

	std::optional<Rectangle> target;
	if (afMetering_ == controls::AfMeteringWindows && !afWindows_.empty()) {
		int minX = statsInputSize_.width, minY = statsInputSize_.height;
		int maxX = 0, maxY = 0;
		for (const Rectangle &window : afWindows_) {
			if (auto mapped = mapAnalogRect(window)) {
				minX = std::min(minX, mapped->x);
				minY = std::min(minY, mapped->y);
				maxX = std::max(maxX, mapped->x + static_cast<int>(mapped->width));
				maxY = std::max(maxY, mapped->y + static_cast<int>(mapped->height));
			}
		}
		if (maxX > minX && maxY > minY)
			target = Rectangle(minX, minY, maxX - minX, maxY - minY);
	} else if (hasScalerCrop_ &&
		   (activeScaler_.compose_width != defaultScaler_.compose_width ||
		    activeScaler_.compose_height != defaultScaler_.compose_height ||
		    activeScaler_.left != defaultScaler_.left ||
		    activeScaler_.top != defaultScaler_.top)) {
		target = mapAnalogRect(scalerCropRectangle());
	}

	qcom_camss_bf_roi hwRoi = {};
	qcom_camss_bf_roi effective = { fullLeft, fullTop, fullWidth, fullHeight };
	if (hasBfRoi_ && target) {
		const int validLeft = fullLeft;
		const int validTop = fullTop;
		const int validRight = fullLeft + fullWidth;
		const int validBottom = fullTop + fullHeight;
		int w = std::clamp<int>(target->width, 80, fullWidth) & ~1;
		int h = std::clamp<int>(target->height, 40, fullHeight) & ~1;
		int x = std::clamp<int>(target->x + static_cast<int>(target->width) / 2 - w / 2,
					validLeft, validRight - w) & ~1;
		int y = std::clamp<int>(target->y + static_cast<int>(target->height) / 2 - h / 2,
					validTop, validBottom - h) & ~1;
		if (x < validLeft)
			x = validLeft;
		if (y < validTop)
			y = validTop;
		if (x + w > validRight)
			w = (validRight - x) & ~1;
		if (y + h > validBottom)
			h = (validBottom - y) & ~1;
		if (w >= 80 && h >= 40) {
			effective = { static_cast<uint16_t>(x), static_cast<uint16_t>(y),
				      static_cast<uint16_t>(w), static_cast<uint16_t>(h) };
			if (effective.left != fullLeft || effective.top != fullTop ||
			    effective.width != fullWidth || effective.height != fullHeight)
				hwRoi = effective;
		}
	}

	activeBfRoi_ = effective;
	if (hasBfRoi_ && pix_ && pix_->isOpen() &&
	    (!bfRoiProgrammed_ ||
	     std::memcmp(&hwRoi, &programmedBfRoi_, sizeof(hwRoi)) != 0)) {
		struct v4l2_ext_control control = {};
		struct v4l2_ext_controls controls = {};
		control.id = V4L2_CID_QCOM_CAMSS_BF_ROI;
		control.size = sizeof(hwRoi);
		control.ptr = &hwRoi;
		controls.which = V4L2_CTRL_WHICH_CUR_VAL;
		controls.count = 1;
		controls.controls = &control;
		int ret = pix_->ioctl(VIDIOC_S_EXT_CTRLS, &controls);
		if (ret) {
			LOG(QcomPipeline, Warning) << "Failed to program BF ROI: " << ret;
			activeBfRoi_ = { fullLeft, fullTop, fullWidth, fullHeight };
		} else {
			programmedBfRoi_ = hwRoi;
			bfRoiProgrammed_ = true;
		}
	}
	updateAfWeights();
}

void QcomCameraData::syncDemux()
{
	if (!hasDemux_ || !pix_ || !pix_->isOpen())
		return;

	const double sqrtRatio = std::sqrt(std::clamp(grGbRatio_, 0.85, 1.15));
	qcom_camss_demux demux = {};
	demux.gain_q10[0] = 1024;
	demux.gain_q10[1] = static_cast<uint16_t>(std::clamp<long>(std::lround(1024.0 / sqrtRatio), 512, 2048));
	demux.gain_q10[2] = static_cast<uint16_t>(std::clamp<long>(std::lround(1024.0 * sqrtRatio), 512, 2048));
	demux.gain_q10[3] = 1024;

	struct v4l2_ext_control control = {};
	struct v4l2_ext_controls controls = {};
	control.id = V4L2_CID_QCOM_CAMSS_DEMUX;
	control.size = sizeof(demux);
	control.ptr = &demux;
	controls.which = V4L2_CTRL_WHICH_CUR_VAL;
	controls.count = 1;
	controls.controls = &control;
	int ret = pix_->ioctl(VIDIOC_S_EXT_CTRLS, &controls);
	if (ret)
		LOG(QcomPipeline, Warning) << "Failed to program Demux gains: " << ret;
}

void QcomCameraData::syncBpc()
{
	if (!hasBpc_ || !pix_ || !pix_->isOpen())
		return;

	qcom_camss_bpc bpc = {};
	bpc.enable = QCOM_CAMSS_BPC_ENABLE_BPC | QCOM_CAMSS_BPC_ENABLE_BCC;
	bpc.sat_value = 4095;
	bpc.fmax = 80;
	bpc.fmin = 48;
	bpc.bcc_offset = 256;
	bpc.offset_hot = 256;
	bpc.offset_cold = 256;

	struct v4l2_ext_control control = {};
	struct v4l2_ext_controls controls = {};
	control.id = V4L2_CID_QCOM_CAMSS_BPC;
	control.size = sizeof(bpc);
	control.ptr = &bpc;
	controls.which = V4L2_CTRL_WHICH_CUR_VAL;
	controls.count = 1;
	controls.controls = &control;
	int ret = pix_->ioctl(VIDIOC_S_EXT_CTRLS, &controls);
	if (ret)
		LOG(QcomPipeline, Warning) << "Failed to program BPC/BCC: " << ret;
}

void QcomCameraData::syncAbf(bool force)
{
	if (!hasAbf_ || !pix_ || !pix_->isOpen())
		return;

	const bool wantEnable = testPatternMode_ == controls::draft::TestPatternModeOff;
	const double gain = std::clamp(aeGain_, 1.0, 16.0);
	if (!force && abfProgrammed_) {
		if (!wantEnable && !abfProgrammedEnabled_)
			return;
		if (wantEnable && abfProgrammedEnabled_ &&
		    std::abs(gain - abfProgrammedGain_) < 0.35)
			return;
	}

	qcom_camss_abf abf = {};
	if (wantEnable) {
		const double gainScale = std::sqrt(gain);
		abf.enable = QCOM_CAMSS_ABF_ENABLE_FILTER |
			     QCOM_CAMSS_ABF_ENABLE_CROSS_PLANE;
		abf.act_th_r = 2;
		abf.act_th_g = 1;
		abf.act_th_b = 1;
		abf.blk_pix_r = 2;
		abf.blk_pix_g = 1;
		abf.blk_pix_b = 1;
		abf.bpc_max_shft = 2;
		abf.bpc_min_shft = 2;
		abf.bpc_offset = 64;
		abf.spatial_wt[0] = 64;
		abf.spatial_wt[1] = 48;
		abf.spatial_wt[2] = 32;
		abf.spatial_wt[3] = 16;
		for (unsigned int i = 0; i < 8; ++i)
			abf.curve_offset[i] = static_cast<uint8_t>(std::clamp<long>(
				std::lround((4.0 + i * 1.5) * gainScale), 0, 255));
		abf.edge_softness[0] = 32;
		abf.edge_softness[1] = 32;
		abf.edge_softness[2] = 8;
		abf.edge_softness[3] = 8;
		abf.noise_preserve_lo = 64;
		abf.noise_preserve_span = 512;
		abf.noise_preserve_base[0] = 192;
		abf.noise_preserve_base[1] = 160;
		for (unsigned int i = 0; i < QCOM_CAMSS_ABF_LUT_ENTRIES; ++i) {
			const double norm = static_cast<double>(i) /
					    (QCOM_CAMSS_ABF_LUT_ENTRIES - 1);
			const double baseStd = 6.0 + 34.0 * std::sqrt(norm);
			abf.noise_std_lut[i] = static_cast<uint16_t>(
				std::clamp<long>(std::lround(baseStd * gainScale), 1, 511));
		}
	}

	struct v4l2_ext_control control = {};
	struct v4l2_ext_controls controls = {};
	control.id = V4L2_CID_QCOM_CAMSS_ABF;
	control.size = sizeof(abf);
	control.ptr = &abf;
	controls.which = V4L2_CTRL_WHICH_CUR_VAL;
	controls.count = 1;
	controls.controls = &control;
	int ret = pix_->ioctl(VIDIOC_S_EXT_CTRLS, &controls);
	if (ret) {
		LOG(QcomPipeline, Warning) << "Failed to program ABF 3.4: " << ret;
		return;
	}

	abfProgrammed_ = true;
	abfProgrammedEnabled_ = wantEnable;
	abfProgrammedGain_ = gain;
}

void QcomCameraData::syncGtm(bool force)
{
	if (!hasGtm_ || !pix_ || !pix_->isOpen())
		return;

	const bool wantEnable = testPatternMode_ == controls::draft::TestPatternModeOff;
	if (!force && gtmProgrammed_ && gtmProgrammedEnabled_ == wantEnable)
		return;

	static constexpr uint16_t kGtmXKnots[QCOM_CAMSS_GTM_ENTRIES] = {
		0, 2, 4, 7, 13, 21, 31, 45, 62, 83,
		107, 137, 169, 201, 233, 265, 297, 329, 361, 428,
		463, 499, 538, 578, 621, 665, 712, 760, 811, 863,
		919, 976, 1037, 1098, 1164, 1230, 1300, 1371, 1447, 1524,
		1605, 1687, 1774, 1861, 1954, 2047, 2146, 2245, 2456, 2679,
		2915, 3429, 3999, 4630, 5323, 6083, 6911, 7812, 8787, 9840,
		10975, 12193, 13499, 14894, 16383,
	};

	qcom_camss_gtm gtm = {};
	if (wantEnable) {
		gtm.enable = 1;
		for (unsigned int i = 0; i < QCOM_CAMSS_GTM_ENTRIES; ++i) {
			const double t = static_cast<double>(kGtmXKnots[i]) / 16383.0;
			const double lift = 1.0 + 0.06 * (1.0 - t) * (1.0 - t);
			gtm.y_ratio_q12[i] = static_cast<uint32_t>(
				std::clamp<long>(std::lround(4096.0 * lift), 0, 262143));
		}
	}

	struct v4l2_ext_control control = {};
	struct v4l2_ext_controls controls = {};
	control.id = V4L2_CID_QCOM_CAMSS_GTM;
	control.size = sizeof(gtm);
	control.ptr = &gtm;
	controls.which = V4L2_CTRL_WHICH_CUR_VAL;
	controls.count = 1;
	controls.controls = &control;
	int ret = pix_->ioctl(VIDIOC_S_EXT_CTRLS, &controls);
	if (ret) {
		LOG(QcomPipeline, Warning) << "Failed to program GTM 1.0: " << ret;
		return;
	}

	gtmProgrammed_ = true;
	gtmProgrammedEnabled_ = wantEnable;
}

const PdafModeSpec *QcomCameraData::activePdafMode() const
{
	if (!afEnabled_ || !pdafCalibration_ || !profile_.pdafModes ||
	    !profile_.pdafModeCount ||
	    testPatternMode_ != controls::draft::TestPatternModeOff)
		return nullptr;

	for (std::size_t i = 0; i < profile_.pdafModeCount; ++i) {
		if (profile_.pdafModes[i].sensorSize == configuredSensorSize_)
			return &profile_.pdafModes[i];
	}
	return nullptr;
}

void QcomCameraData::syncPdaf()
{
	pdafActive_ = false;
	if (!hasPdaf_ || !pix_ || !pix_->isOpen())
		return;

	const PdafModeSpec *mode = activePdafMode();
	qcom_camss_pdaf_cfg cfg = {};
	if (mode) {
		cfg.enable = 1;
		cfg.vc = mode->vc;
		cfg.dt = mode->dt;
		cfg.width = mode->width;
		cfg.height = mode->height;
		cfg.stride = mode->stride;
	}

	struct v4l2_ext_control control = {};
	struct v4l2_ext_controls controls = {};
	control.id = V4L2_CID_QCOM_CAMSS_PDAF;
	control.size = sizeof(cfg);
	control.ptr = &cfg;
	controls.which = V4L2_CTRL_WHICH_CUR_VAL;
	controls.count = 1;
	controls.controls = &control;
	int ret = pix_->ioctl(VIDIOC_S_EXT_CTRLS, &controls);
	if (ret) {
		LOG(QcomPipeline, Warning) << "Failed to configure sideband PDAF: " << ret;
		return;
	}

	pdafActive_ = (mode != nullptr);
	if (pdafActive_) {
		LOG(QcomPipeline, Info)
			<< "Enabled sideband VC=" << static_cast<unsigned int>(mode->vc)
			<< " DT=" << utils::hex(mode->dt) << " PDAF ("
			<< mode->width << "x" << mode->height
			<< ", stride " << mode->stride << ") for " << sensorModel_;
	}
}

PdafResult QcomCameraData::measurePdaf()
{
	PdafResult result;
	const PdafModeSpec *mode = activePdafMode();
	if (!pdafActive_ || !mode || !pdafCalibration_ || !video_ || !video_->isOpen())
		return result;

	/* Map active AF window (or default center window) to normalized image ROI. */
	double normX = 0.25, normY = 0.35, normW = 0.50, normH = 0.30;
	if (afMetering_ == controls::AfMeteringWindows && !afWindows_.empty() &&
	    statsInputSize_.width > 0 && statsInputSize_.height > 0) {
		Rectangle win = afWindows_.front().boundedTo(analogCrop_);
		if (win.width && win.height) {
			win = win.transformedBetween(analogCrop_, Rectangle(statsInputSize_));
			if (!!(transform_ & Transform::HFlip))
				win.x = statsInputSize_.width - (win.x + win.width);
			if (!!(transform_ & Transform::VFlip))
				win.y = statsInputSize_.height - (win.y + win.height);
			normX = static_cast<double>(win.x) / statsInputSize_.width;
			normY = static_cast<double>(win.y) / statsInputSize_.height;
			normW = static_cast<double>(win.width) / statsInputSize_.width;
			normH = static_cast<double>(win.height) / statsInputSize_.height;
		}
	}

	PdafRoiSlice slice = PdafEngine::planSlice(*mode, normX, normY, normW, normH);
	if (!slice.copyLines)
		return result;

	pdafBuf_.resize(static_cast<std::size_t>(slice.copyLines) * mode->stride);
	qcom_camss_pdaf_buf req = {};
	req.version = QCOM_CAMSS_PDAF_VERSION;
	req.offset_y = slice.offsetY;
	req.copy_lines = slice.copyLines;
	req.data = reinterpret_cast<uint64_t>(pdafBuf_.data());

	int ret = video_->ioctl(VIDIOC_QCOM_CAMSS_GET_PDAF, &req);
	if (ret)
		return result;
	if (req.width != mode->width || req.height != mode->height ||
	    req.stride != mode->stride || req.copy_lines < slice.copyLines)
		return result;

	result = PdafEngine::compute(*pdafCalibration_, *mode, pdafBuf_.data(),
				     slice, transform_);
	result.sequence = req.sequence;
	return result;
}

void QcomCameraData::stopTofAssistIfActive()
{
	if (tofAssist_)
		tofAssist_->stopAssist();
}

TofDepthRoiSample QcomCameraData::measureTofDepth(uint64_t minTimestampNs) const
{
	if (!tofAssist_)
		return {};

	const Size arraySize = analogCrop_.width && analogCrop_.height
				       ? analogCrop_.size()
				       : Size{ 3280, 2460 };
	const Rectangle arrayBounds(analogCrop_.width && analogCrop_.height
					      ? analogCrop_
					      : Rectangle(arraySize));
	Rectangle roi;
	bool haveRoi = false;

	if (afMetering_ == controls::AfMeteringWindows && !afWindows_.empty()) {
		int minX = arrayBounds.x + static_cast<int>(arrayBounds.width);
		int minY = arrayBounds.y + static_cast<int>(arrayBounds.height);
		int maxX = arrayBounds.x;
		int maxY = arrayBounds.y;
		for (const Rectangle &w : afWindows_) {
			Rectangle bounded = w.boundedTo(arrayBounds);
			if (!bounded.width || !bounded.height)
				continue;
			minX = std::min(minX, bounded.x);
			minY = std::min(minY, bounded.y);
			maxX = std::max(maxX, bounded.x + static_cast<int>(bounded.width));
			maxY = std::max(maxY, bounded.y + static_cast<int>(bounded.height));
		}
		if (maxX > minX && maxY > minY) {
			roi = Rectangle(minX, minY, static_cast<unsigned int>(maxX - minX),
					static_cast<unsigned int>(maxY - minY));
			haveRoi = true;
		}
	} else if (afMetering_ == controls::AfMeteringAuto &&
		   faceDetectMode_ != controls::draft::FaceDetectModeOff &&
		   !hwFaces_.empty() &&
		   statsInputSize_.width > 0 && statsInputSize_.height > 0) {
		Rectangle face = hwFaces_.front().rect.boundedTo(Rectangle(statsInputSize_));
		if (face.width && face.height) {
			if (!!(transform_ & Transform::HFlip))
				face.x = statsInputSize_.width - (face.x + static_cast<int>(face.width));
			if (!!(transform_ & Transform::VFlip))
				face.y = statsInputSize_.height - (face.y + static_cast<int>(face.height));
			roi = face.transformedBetween(Rectangle(statsInputSize_), arrayBounds);
			haveRoi = roi.width > 0 && roi.height > 0;
		}
	} else if (hasScalerCrop_) {
		Rectangle crop = scalerCropRectangle().boundedTo(arrayBounds);
		if (crop.width && crop.height) {
			unsigned int rw = std::max(1U, crop.width * 2 / 5);
			unsigned int rh = std::max(1U, crop.height * 2 / 5);
			roi = Rectangle(crop.x + static_cast<int>((crop.width - rw) / 2),
					crop.y + static_cast<int>((crop.height - rh) / 2),
					rw, rh);
			haveRoi = true;
		}
	}

	if (!haveRoi) {
		unsigned int rw = std::max(1U, arrayBounds.width * 3 / 10);
		unsigned int rh = std::max(1U, arrayBounds.height * 3 / 10);
		roi = Rectangle(arrayBounds.x + static_cast<int>((arrayBounds.width - rw) / 2),
				arrayBounds.y + static_cast<int>((arrayBounds.height - rh) / 2),
				rw, rh);
	}

	/* Project IMX520 (0x0101=0x02, Y-inverted vs IRS2381C) onto ToF intrinsics. */
	static constexpr double kImx520FocalPx = 2.92 / 0.00112;
	static constexpr double kImx520Cx = 1640.0;
	static constexpr double kImx520Cy = 1232.0;
	const TofIntrinsics lens = tofAssist_->intrinsics();

	auto projectX = [&](double ax) -> double {
		return lens.cx + ((ax - kImx520Cx) / kImx520FocalPx) * lens.fx;
	};
	auto projectY = [&](double ay) -> double {
		return lens.cy - ((ay - kImx520Cy) / kImx520FocalPx) * lens.fy;
	};

	const double fx0 = projectX(roi.x);
	const double fy0 = projectY(roi.y);
	const double fx1 = projectX(roi.x + roi.width);
	const double fy1 = projectY(roi.y + roi.height);

	int tx0 = static_cast<int>(std::floor(std::min(fx0, fx1)));
	int ty0 = static_cast<int>(std::floor(std::min(fy0, fy1)));
	int tx1 = static_cast<int>(std::ceil(std::max(fx0, fx1)));
	int ty1 = static_cast<int>(std::ceil(std::max(fy0, fy1)));

	if (tx1 - tx0 < 16) {
		int cx = (tx0 + tx1) / 2;
		tx0 = cx - 8;
		tx1 = cx + 8;
	}
	if (ty1 - ty0 < 16) {
		int cy = (ty0 + ty1) / 2;
		ty0 = cy - 8;
		ty1 = cy + 8;
	}

	tx0 = std::clamp(tx0, 0, static_cast<int>(TofDemodulator::kWidth));
	ty0 = std::clamp(ty0, 0, static_cast<int>(TofDemodulator::kHeight));
	tx1 = std::clamp(tx1, tx0, static_cast<int>(TofDemodulator::kWidth));
	ty1 = std::clamp(ty1, ty0, static_cast<int>(TofDemodulator::kHeight));

	return tofAssist_->sampleDepth(tx0, ty0, tx1, ty1, minTimestampNs);
}

void QcomCameraData::syncLsc(bool force)
{
	if (!hasLsc_ || !pix_ || !pix_->isOpen())
		return;

	const bool wantEnable = !lscCalibration_.tables.empty() &&
				testPatternMode_ == controls::draft::TestPatternModeOff;
	if (!force && lscProgrammed_) {
		if (!wantEnable && !lscProgrammedEnabled_)
			return;
		if (wantEnable && lscProgrammedEnabled_ &&
		    lscProgrammedCrop_ == analogCrop_ &&
		    lscProgrammedTransform_ == transform_ &&
		    (lscCalibration_.tables.size() <= 1 ||
		     std::abs(colourTemperature_ - lscProgrammedCct_) < 150.0))
			return;
	}

	qcom_camss_lsc lsc = {};
	if (wantEnable) {
		const Size fullSize = activeAreaSize_.isNull()
			? profile_.fullInputSize
			: activeAreaSize_;
		lsc = buildHardwareLsc(lscCalibration_, colourTemperature_,
				       fullSize, analogCrop_, transform_);
	}

	struct v4l2_ext_control control = {};
	struct v4l2_ext_controls controls = {};
	control.id = V4L2_CID_QCOM_CAMSS_LSC;
	control.size = sizeof(lsc);
	control.ptr = &lsc;
	controls.which = V4L2_CTRL_WHICH_CUR_VAL;
	controls.count = 1;
	controls.controls = &control;
	int ret = pix_->ioctl(VIDIOC_S_EXT_CTRLS, &controls);
	if (ret) {
		LOG(QcomPipeline, Warning) << "Failed to program LSC mesh: " << ret;
		return;
	}

	lscProgrammed_ = true;
	lscProgrammedEnabled_ = wantEnable;
	lscProgrammedCct_ = colourTemperature_;
	lscProgrammedCrop_ = analogCrop_;
	lscProgrammedTransform_ = transform_;
}

void QcomCameraData::updateAfWeights()
{
	afWeights_.fill(0.0);
	if (statsInputSize_.width <= 128 || statsInputSize_.height <= 64) {
		afWeights_[QCOM_CAMSS_BF_ROIS / 2] = 1.0;
		return;
	}

	const unsigned int roiLeft = activeBfRoi_.width ? activeBfRoi_.left : 64;
	const unsigned int roiTop = activeBfRoi_.height ? activeBfRoi_.top : 32;
	const unsigned int roiWidth = activeBfRoi_.width ? activeBfRoi_.width : (statsInputSize_.width - 128);
	const unsigned int roiHeight = activeBfRoi_.height ? activeBfRoi_.height : (statsInputSize_.height - 64);
	const Size cell{ (roiWidth / 5) & ~1U, (roiHeight / 5) & ~1U };

	std::optional<Point> fallbackCenter;
	if (afMetering_ == controls::AfMeteringWindows && !afWindows_.empty()) {
		/* Match the BF layout programmed by vfe_stats_bf_dmi(). */
		for (Rectangle window : afWindows_) {
			window = window.boundedTo(analogCrop_);
			if (!window.width || !window.height)
				continue;
			window = window.transformedBetween(analogCrop_, Rectangle(statsInputSize_));
			if (!!(transform_ & Transform::HFlip))
				window.x = statsInputSize_.width - (window.x + window.width);
			if (!!(transform_ & Transform::VFlip))
				window.y = statsInputSize_.height - (window.y + window.height);

			if (!fallbackCenter)
				fallbackCenter = window.center();

			for (unsigned int i = 0; i < afWeights_.size(); ++i) {
				Rectangle region{ static_cast<int>(roiLeft + cell.width * (i % 5)),
						  static_cast<int>(roiTop + cell.height * (i / 5)), cell };
				Rectangle overlap = region.boundedTo(window);
				afWeights_[i] += overlap.width * overlap.height;
			}
		}
	} else if (afMetering_ == controls::AfMeteringAuto && afWindows_.empty() &&
		   faceDetectMode_ != controls::draft::FaceDetectModeOff &&
		   !hwFaces_.empty()) {
		/* Bias auto-focus weights toward the primary hardware-detected face. */
		const Rectangle &face = hwFaces_.front().rect;
		fallbackCenter = face.center();
		for (unsigned int i = 0; i < afWeights_.size(); ++i) {
			Rectangle region{ static_cast<int>(roiLeft + cell.width * (i % 5)),
					  static_cast<int>(roiTop + cell.height * (i / 5)), cell };
			Rectangle overlap = region.boundedTo(face);
			afWeights_[i] += overlap.width * overlap.height;
		}
	}
	double area = std::accumulate(afWeights_.begin(), afWeights_.end(), 0.0);
	if (!area) {
		unsigned int best = QCOM_CAMSS_BF_ROIS / 2;
		if (fallbackCenter) {
			double bestDist = std::numeric_limits<double>::max();
			for (unsigned int i = 0; i < afWeights_.size(); ++i) {
				Rectangle region{ static_cast<int>(roiLeft + cell.width * (i % 5)),
						  static_cast<int>(roiTop + cell.height * (i / 5)), cell };
				Point center = region.center();
				double dx = center.x - fallbackCenter->x;
				double dy = center.y - fallbackCenter->y;
				double dist = dx * dx + dy * dy;
				if (dist < bestDist) {
					bestDist = dist;
					best = i;
				}
			}
		}
		afWeights_[best] = 1.0;
		return;
	}
	for (double &weight : afWeights_)
		weight /= area;
}

double QcomCameraData::focusScore() const
{
	double score = 0.0;
	for (unsigned int i = 0; i < afWeights_.size(); ++i) {
		const uint64_t *roi = &bf_[1 + i * 4];
		score += afWeights_[i] * ((roi[1] & 0xffffffffffULL) +
					  (roi[3] & 0xffffffffffULL));
	}
	return score;
}

void QcomCameraData::startAfScan(uint64_t timestamp)
{
	if (!afEnabled_)
		return;

	afOriginalPosition_ = afPosition_;
	afBestStep_ = afModel_->afCodeToStep(afPosition_);
	afBestScore_ = -1.0;
	afFineSamples_ = 0;
	afUsedPdaf_ = false;
	afPdafConfirmed_ = false;
	afPdafAttempts_ = 0;
	afPdafDefocusStreak_ = 0;
	afUsedTof_ = false;
	afTofPendingStart_ = false;
	afTofFineExtensions_ = 0;
	afTofDefocusStreak_ = 0;
	afSearch_.reset();
	afSceneChange_.reset();
	if (tofAssistEligible())
		tofAssist_->ensureCalibrationAsync();
	afNextEval_ = timestamp
		? ((pdafActive_ || tofAssistEligible())
			   ? timestamp
			   : timestamp + kAfSettleFrames * frameDurationNs_)
		: 0;
	afState_ = controls::AfStateScanning;
	afStage_ = AfStage::Warmup;
	LOG(QcomPipeline, Debug) << "AF scan started at code " << afOriginalPosition_;
}

void QcomCameraData::completeAfScan(bool success)
{
	stopTofAssistIfActive();
	if (success) {
		refreshAfModel();
		afBestStep_ = afModel_->afCodeToStep(afPosition_);
		afStep_ = afBestStep_;
		afStage_ = AfStage::Idle;
		afState_ = controls::AfStateFocused;
		LOG(QcomPipeline, Info) << "AF focused at step " << afBestStep_
					<< " code " << afModel_->afStepToCode(afBestStep_);
	} else {
		afStage_ = AfStage::Restore;
		afState_ = controls::AfStateFailed;
		afStep_ = afModel_->afCodeToStep(afOriginalPosition_);
		if (startAfMove(afStep_))
			return;
		LOG(QcomPipeline, Info) << "AF scan failed";
	}

	if (success && afDeferredPause_) {
		afPaused_ = true;
		afDeferredPause_ = false;
		afPauseState_ = controls::AfPauseStatePaused;
	}
}

void QcomCameraData::updateAf(uint64_t timestamp, bool aeSettled)
{
	if (!afEnabled_)
		return;

	if (afMode_ != controls::AfModeContinuous &&
	    afMode_ != controls::AfModeAuto) {
		afStage_ = AfStage::Idle;
		return;
	}

	if (afPaused_) {
		if (afStage_ == AfStage::Warmup || afStage_ == AfStage::Pdaf ||
		    afStage_ == AfStage::Tof || afStage_ == AfStage::Coarse ||
		    afStage_ == AfStage::Fine || afStage_ == AfStage::Confirm ||
		    afStage_ == AfStage::Restore)
			return;
	}

	if (afStage_ == AfStage::Idle) {
		if (timestamp < lensReadyTimestamp() || trackAfGravity())
			return;
		if (afMode_ == controls::AfModeContinuous && !afPaused_) {
			if (afSceneChange_.update(focusScore())) {
				LOG(QcomPipeline, Debug)
					<< "AF scene stabilized after focus change";
				startAfScan(timestamp);
				return;
			}
			if (pdafActive_ && !afLowLight_ &&
			    (++afPdafIdleCounter_ % 3U == 0)) {
				PdafResult pd = measurePdaf();
				double thresh = afModel_->fineStep(false) * 2.5;
				if (pd.valid && pd.confidence >= 0.22 &&
				    std::abs(pd.defocusSteps) >= thresh) {
					if (++afPdafDefocusStreak_ >= 3U) {
						LOG(QcomPipeline, Debug)
							<< "PDAF defocus trigger: phase="
							<< pd.phasePx << " conf=" << pd.confidence
							<< " defocus=" << pd.defocusSteps;
						startAfScan(timestamp);
					}
				} else {
					afPdafDefocusStreak_ = 0;
				}
			}
			if (tofAssistEligible() && tofAssist_->isUserStreaming() &&
			    (++afTofIdleCounter_ % 5U == 0)) {
				const uint64_t now = monotonicNs();
				const uint64_t minTs = now > 200ULL * 1000 * 1000
							       ? now - 200ULL * 1000 * 1000
							       : 0;
				TofDepthRoiSample sample = measureTofDepth(minTs);
				if (sample.valid) {
					int targetPos = afModel_->positionForDistance(sample.depthMm);
					int targetStep = std::clamp(targetPos - afModel_->nearPosition(),
								    static_cast<int>(afModel_->nearStep()),
								    static_cast<int>(afModel_->farStep()));
					int curStep = static_cast<int>(afModel_->afCodeToStep(afPosition_));
					double thresh = afModel_->fineStep(false) * 2.5;
					if (std::abs(targetStep - curStep) >= thresh) {
						if (++afTofDefocusStreak_ >= 3U) {
							LOG(QcomPipeline, Debug)
								<< "ToF defocus trigger: depth="
								<< sample.depthMm << " mm, curStep="
								<< curStep << " targetStep=" << targetStep;
							startAfScan(timestamp);
						}
					} else {
						afTofDefocusStreak_ = 0;
					}
				} else {
					afTofDefocusStreak_ = 0;
				}
			}
		}
		return;
	}

	if (!afNextEval_) {
		afNextEval_ = timestamp + ((pdafActive_ || tofAssistEligible())
						   ? frameDurationNs_
						   : kAfSettleFrames * frameDurationNs_);
		return;
	}

	if (timestamp < std::max(afNextEval_, lensReadyTimestamp()))
		return;

	double score = focusScore();

	if (afStage_ == AfStage::Warmup) {
		if (!aeSettled)
			return;
		refreshAfModel();
		afLowLight_ = aecLuma_ && lgAfLowLight(*aecLuma_);
		LOG(QcomPipeline, Debug) << "AF search luma "
					 << aecLuma_.value_or(0.0)
					 << " low light " << afLowLight_;

		if (pdafActive_ && !afLowLight_) {
			PdafResult pd = measurePdaf();
			if (pd.valid) {
				int curStep = static_cast<int>(afModel_->afCodeToStep(afPosition_));
				int fineStep = static_cast<int>(afModel_->fineStep(false));
				afStep_ = curStep;
				afBestStep_ = curStep;
				afBestScore_ = score;
				afUsedPdaf_ = true;

				LOG(QcomPipeline, Info)
					<< "PDAF initial: step=" << curStep
					<< " phase=" << std::setprecision(3) << pd.phasePx
					<< " conf=" << pd.confidence
					<< " dcc=" << pd.dcc
					<< " defocus=" << pd.defocusSteps;

				if (std::abs(pd.defocusSteps) <= fineStep * 0.6 && score > 0.0) {
					afPdafConfirmed_ = true;
					completeAfScan(true);
					return;
				}

				double damping = std::abs(pd.defocusSteps) > 120.0 ? 0.95 : 1.0;
				int delta = static_cast<int>(std::lround(pd.defocusSteps * damping));
				int target = std::clamp<int>(curStep + delta,
							     afModel_->nearStep(),
							     afModel_->farStep());
				if (target == curStep) {
					afPdafConfirmed_ = true;
					int start = std::max<int>(afModel_->nearStep(), curStep - fineStep);
					afFineEndStep_ = std::min<int>(afModel_->farStep(), curStep + fineStep);
					afStep_ = start;
					if (startAfMove(afStep_))
						return;
					afNextEval_ = timestamp + kAfSettleNs;
					afStage_ = AfStage::Fine;
					return;
				}

				afStep_ = target;
				afPdafAttempts_ = 1;
				if (startAfMove(afStep_))
					return;
				afNextEval_ = timestamp + kAfSettleNs;
				afStage_ = AfStage::Pdaf;
				return;
			}
		}

		if (tofAssistEligible()) {
			if (tofAssist_->isCalibrationLoading()) {
				afTofPendingStart_ = true;
				afTofWaitDeadlineNs_ = monotonicNs() + kTofCalWaitNs;
				afNextEval_ = timestamp;
				afStage_ = AfStage::Tof;
				return;
			}
			if (tofAssist_->startAssist() == 0) {
				const uint64_t now = monotonicNs();
				afTofPendingStart_ = false;
				afTofScanStartNs_ = (tofAssist_->isUserStreaming() &&
						     now > 100ULL * 1000 * 1000)
							    ? now - 100ULL * 1000 * 1000
							    : now;
				afTofWaitDeadlineNs_ = now + kTofAssistTimeoutNs;
				afNextEval_ = timestamp;
				afStage_ = AfStage::Tof;
				return;
			}
		}

		afStep_ = afModel_->farStep();
		if (startAfMove(afStep_))
			return;
		afNextEval_ = timestamp + kAfSettleNs;
		afStage_ = AfStage::Coarse;
		return;
	}

	if (afStage_ == AfStage::Tof) {
		auto fallbackToCoarse = [&]() {
			stopTofAssistIfActive();
			afUsedTof_ = false;
			afTofPendingStart_ = false;
			afSearch_.reset();
			afStep_ = afModel_->farStep();
			if (startAfMove(afStep_))
				return;
			afNextEval_ = timestamp + kAfSettleNs;
			afStage_ = AfStage::Coarse;
		};

		if (afTofPendingStart_) {
			if (tofAssist_->isCalibrationLoading()) {
				if (monotonicNs() < afTofWaitDeadlineNs_)
					return;
				fallbackToCoarse();
				return;
			}
			afTofPendingStart_ = false;
			if (tofAssist_->startAssist() == 0) {
				const uint64_t now = monotonicNs();
				afTofScanStartNs_ = (tofAssist_->isUserStreaming() &&
						     now > 100ULL * 1000 * 1000)
							    ? now - 100ULL * 1000 * 1000
							    : now;
				afTofWaitDeadlineNs_ = now + kTofAssistTimeoutNs;
				return;
			}
			fallbackToCoarse();
			return;
		}

		TofDepthRoiSample sample = measureTofDepth(afTofScanStartNs_);
		if (!sample.haveFreshFrame) {
			if (monotonicNs() < afTofWaitDeadlineNs_)
				return;
			LOG(QcomPipeline, Debug) << "ToF AF timed out waiting for frame; falling back to CDAF";
			fallbackToCoarse();
			return;
		}

		stopTofAssistIfActive();
		if (!sample.valid) {
			LOG(QcomPipeline, Debug)
				<< "ToF AF invalid ROI (valid=" << sample.validPixels
				<< "/" << sample.roiPixels << ", depth=" << sample.depthMm
				<< " mm); falling back to CDAF";
			fallbackToCoarse();
			return;
		}

		int targetPos = afModel_->positionForDistance(sample.depthMm);
		int targetStep = std::clamp(targetPos - afModel_->nearPosition(),
					    static_cast<int>(afModel_->nearStep()),
					    static_cast<int>(afModel_->farStep()));
		int fineStep = static_cast<int>(afModel_->fineStep(afLowLight_));

		afUsedTof_ = true;
		afTofFineExtensions_ = 0;
		afBestStep_ = targetStep;
		afBestScore_ = -1.0;
		afSearch_.reset();
		afFineSamples_ = 0;

		LOG(QcomPipeline, Info)
			<< "ToF AF: depth=" << sample.depthMm << " mm"
			<< " (valid=" << sample.validPixels << "/" << sample.roiPixels
			<< ", iqr=" << sample.iqrMm << " mm)"
			<< " -> target step=" << targetStep
			<< " (fineStep=" << fineStep << ")";

		afFineStartStep_ = std::max<int>(afModel_->nearStep(), targetStep - fineStep);
		afFineEndStep_ = std::min<int>(afModel_->farStep(), targetStep + fineStep);
		afStep_ = afFineStartStep_;
		if (startAfMove(afStep_))
			return;
		afNextEval_ = timestamp + kAfSettleNs;
		afStage_ = AfStage::Fine;
		return;
	}

	if (afStage_ == AfStage::Pdaf) {
		if (score > afBestScore_) {
			afBestScore_ = score;
			afBestStep_ = afStep_;
		}

		PdafResult pd = measurePdaf();
		int fineStep = static_cast<int>(afModel_->fineStep(afLowLight_));
		if (pd.valid) {
			LOG(QcomPipeline, Debug)
				<< "PDAF iter " << afPdafAttempts_
				<< ": step=" << afStep_
				<< " phase=" << std::setprecision(3) << pd.phasePx
				<< " conf=" << pd.confidence
				<< " defocus=" << pd.defocusSteps;

			int residual = static_cast<int>(std::lround(pd.defocusSteps));
			if (std::abs(pd.defocusSteps) <= fineStep * 0.7 && score > 0.0) {
				afPdafConfirmed_ = true;
				completeAfScan(true);
				return;
			}

			if (std::abs(pd.defocusSteps) <= fineStep * 1.4 || afPdafAttempts_ >= 2) {
				afPdafConfirmed_ = std::abs(pd.defocusSteps) <= fineStep * 1.8;
				int center = std::clamp<int>(afStep_ + residual,
							     afModel_->nearStep(),
							     afModel_->farStep());
				int start = std::max<int>(afModel_->nearStep(), center - fineStep);
				afFineEndStep_ = std::min<int>(afModel_->farStep(), center + fineStep);
				afStep_ = start;
				if (startAfMove(afStep_))
					return;
				afNextEval_ = timestamp + kAfSettleNs;
				afStage_ = AfStage::Fine;
				return;
			}

			int delta = static_cast<int>(std::lround(pd.defocusSteps * 0.95));
			int target = std::clamp<int>(afStep_ + delta,
						     afModel_->nearStep(),
						     afModel_->farStep());
			if (target == afStep_) {
				afPdafConfirmed_ = true;
				int start = std::max<int>(afModel_->nearStep(), afStep_ - fineStep);
				afFineEndStep_ = std::min<int>(afModel_->farStep(), afStep_ + fineStep);
				afStep_ = start;
				if (startAfMove(afStep_))
					return;
				afNextEval_ = timestamp + kAfSettleNs;
				afStage_ = AfStage::Fine;
				return;
			}

			afStep_ = target;
			afPdafAttempts_++;
			if (startAfMove(afStep_))
				return;
			afNextEval_ = timestamp + kAfSettleNs;
			return;
		}

		/* Lost PDAF confidence mid-jump: fall back cleanly to full CDAF sweep. */
		afUsedPdaf_ = false;
		afPdafConfirmed_ = false;
		afSearch_.reset();
		afStep_ = afModel_->farStep();
		if (startAfMove(afStep_))
			return;
		afNextEval_ = timestamp + kAfSettleNs;
		afStage_ = AfStage::Coarse;
		return;
	}

	if (afStage_ == AfStage::Coarse || afStage_ == AfStage::Fine) {
		if (score > afBestScore_) {
			afBestScore_ = score;
			afBestStep_ = afStep_;
		}
	}

	if (afStage_ == AfStage::Coarse) {
		unsigned int step = afModel_->coarseStep(afLowLight_);
		bool slopeStopped = afSearch_.update(score, afLowLight_);
		if (slopeStopped)
			LOG(QcomPipeline, Debug)
				<< "AF coarse peak passed: "
				<< afSearch_.downCount() << " down samples in "
				<< afSearch_.sampleCount() << " total samples";
		if (slopeStopped ||
		    afStep_ == static_cast<int>(afModel_->nearStep())) {
			int range = afModel_->coarseStep(afLowLight_);
			int start = std::max<int>(afModel_->nearStep(), afBestStep_ - range);
			afFineEndStep_ = std::min<int>(afModel_->farStep(), afBestStep_ + range);
			afStep_ = start;
			if (startAfMove(afStep_))
				return;
			afNextEval_ = timestamp + kAfSettleNs;
			afStage_ = AfStage::Fine;
		} else {
			afStep_ = std::max<int>(afModel_->nearStep(),
						 afStep_ - static_cast<int>(step));
			if (startAfMove(afStep_))
				return;
			afNextEval_ = timestamp + kAfSettleNs;
		}
		return;
	}

	if (afStage_ == AfStage::Fine) {
		afFineSamples_++;
		afSearch_.update(score, afLowLight_);
		if (afStep_ >= afFineEndStep_) {
			if (afUsedTof_ && afTofFineExtensions_ < 2) {
				int fineStep = static_cast<int>(afModel_->fineStep(afLowLight_));
				if (afBestStep_ == afFineEndStep_ &&
				    afFineEndStep_ < static_cast<int>(afModel_->farStep())) {
					int nextStep = std::min<int>(afModel_->farStep(),
								     afFineEndStep_ + fineStep);
					afFineEndStep_ = std::min<int>(afModel_->farStep(),
								       afFineEndStep_ + 2 * fineStep);
					afTofFineExtensions_++;
					afStep_ = nextStep;
					if (startAfMove(afStep_))
						return;
					afNextEval_ = timestamp + kAfSettleNs;
					return;
				}
				if (afBestStep_ == afFineStartStep_ &&
				    afFineStartStep_ > static_cast<int>(afModel_->nearStep())) {
					int newStart = std::max<int>(afModel_->nearStep(),
								     afFineStartStep_ - 2 * fineStep);
					afFineEndStep_ = std::max<int>(newStart, afFineStartStep_ - fineStep);
					afFineStartStep_ = newStart;
					afTofFineExtensions_++;
					afStep_ = newStart;
					if (startAfMove(afStep_))
						return;
					afNextEval_ = timestamp + kAfSettleNs;
					return;
				}
			}
			afStep_ = afBestStep_;
			if (startAfMove(afBestStep_))
				return;
			afNextEval_ = timestamp + kAfSettleNs;
			afStage_ = AfStage::Confirm;
		} else {
			unsigned int step = afModel_->fineStep(afLowLight_);
			afStep_ = std::min<int>(afFineEndStep_, afStep_ + step);
			if (startAfMove(afStep_))
				return;
			afNextEval_ = timestamp + kAfSettleNs;
		}
		return;
	}

	if (afStage_ == AfStage::Confirm) {
		LgAfResult result{ afFineSamples_, afSearch_.peakScore(),
				   afSearch_.focusRange(), afSearch_.maximumRise() };
		bool cdafOk = lgAfScanSucceeded(
			result, afModel_->nearPosition() + afBestStep_,
			afModel_->positionForDistance(200),
			afModel_->positionForDistance(700));
		bool success = score > 0.0 &&
			       ((afUsedPdaf_ && afPdafConfirmed_) || afUsedTof_ || cdafOk);
		LOG(QcomPipeline, Debug) << "AF result peak " << result.peakScore
			<< " range " << result.focusRange << " rise " << result.maximumRise
			<< " fine samples " << result.fineSamples
			<< " pdaf " << (afUsedPdaf_ && afPdafConfirmed_)
			<< " tof " << afUsedTof_
			<< " success " << success;
		completeAfScan(success);
		return;
	}

	if (afStage_ == AfStage::Restore) {
		afSceneChange_.reset();
		afStage_ = AfStage::Idle;
		if (afDeferredPause_) {
			afPaused_ = true;
			afDeferredPause_ = false;
			afPauseState_ = controls::AfPauseStatePaused;
		}
		return;
	}
}


} /* namespace libcamera */
