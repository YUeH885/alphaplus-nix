/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include "qcom_internal.h"

namespace libcamera {

Rectangle QcomCameraData::scalerCropRectangle() const
{
	const double scaleX = static_cast<double>(analogCrop_.width) / activeScaler_.compose_width;
	const double scaleY = static_cast<double>(analogCrop_.height) / activeScaler_.compose_height;
	const unsigned int width = static_cast<unsigned int>(std::lround(scalerOutput_.width * scaleX));
	const unsigned int height = static_cast<unsigned int>(std::lround(scalerOutput_.height * scaleY));
	int offsetX = static_cast<int>(std::lround(activeScaler_.left * scaleX));
	int offsetY = static_cast<int>(std::lround(activeScaler_.top * scaleY));
	if (!!(transform_ & Transform::HFlip))
		offsetX = std::max(0, static_cast<int>(analogCrop_.width) - offsetX - static_cast<int>(width));
	if (!!(transform_ & Transform::VFlip))
		offsetY = std::max(0, static_cast<int>(analogCrop_.height) - offsetY - static_cast<int>(height));

	return { analogCrop_.x + offsetX, analogCrop_.y + offsetY, width, height };
}

Rectangle QcomCameraData::minScalerCropRectangle() const
{
	const unsigned int maxComposeW = std::max<unsigned int>(defaultScaler_.compose_width,
								statsInputSize_.width & ~1U);
	const unsigned int maxComposeH = std::max<unsigned int>(defaultScaler_.compose_height,
								statsInputSize_.height & ~1U);
	if (!maxComposeW || !maxComposeH || !scalerOutput_.width || !scalerOutput_.height)
		return analogCrop_;

	const unsigned int minW = std::max<unsigned int>(
		1U, static_cast<unsigned int>(std::lround(static_cast<double>(analogCrop_.width) *
							  scalerOutput_.width / maxComposeW)));
	const unsigned int minH = std::max<unsigned int>(
		1U, static_cast<unsigned int>(std::lround(static_cast<double>(analogCrop_.height) *
							  scalerOutput_.height / maxComposeH)));
	return { analogCrop_.x, analogCrop_.y,
		 std::min(minW, analogCrop_.width),
		 std::min(minH, analogCrop_.height) };
}

void QcomCameraData::setScalerCrop(const Rectangle &request)
{
	const Rectangle crop = request.boundedTo(analogCrop_);
	if (!crop.width || !crop.height) {
		activeScaler_ = defaultScaler_;
		return;
	}

	const double fullWidth = static_cast<double>(analogCrop_.width) * scalerOutput_.width /
				 defaultScaler_.compose_width;
	const double fullHeight = static_cast<double>(analogCrop_.height) * scalerOutput_.height /
				  defaultScaler_.compose_height;
	const double maxZoom = std::min(static_cast<double>(statsInputSize_.width) /
						defaultScaler_.compose_width,
					static_cast<double>(statsInputSize_.height) /
						defaultScaler_.compose_height);
	const double zoom = std::clamp(std::min(fullWidth / crop.width, fullHeight / crop.height),
				       1.0, maxZoom);
	const auto roundEven = [](double value) { return std::lround(value / 2) * 2; };
	const long width = std::min<long>(roundEven(defaultScaler_.compose_width * zoom),
					  statsInputSize_.width & ~1U);
	const long height = std::min<long>(roundEven(defaultScaler_.compose_height * zoom),
					   statsInputSize_.height & ~1U);
	double centreX = crop.x - analogCrop_.x + crop.width / 2.0;
	double centreY = crop.y - analogCrop_.y + crop.height / 2.0;
	if (!!(transform_ & Transform::HFlip))
		centreX = analogCrop_.width - centreX;
	if (!!(transform_ & Transform::VFlip))
		centreY = analogCrop_.height - centreY;
	const long left = std::clamp(roundEven(centreX * width / analogCrop_.width -
					       scalerOutput_.width / 2.0),
				     0L, width - scalerOutput_.width);
	const long top = std::clamp(roundEven(centreY * height / analogCrop_.height -
					      scalerOutput_.height / 2.0),
				    0L, height - scalerOutput_.height);
	activeScaler_ = { static_cast<uint16_t>(width), static_cast<uint16_t>(height),
			  static_cast<uint16_t>(left), static_cast<uint16_t>(top) };
}

qcom_camss_ife_config QcomCameraData::ifeConfiguration() const
{
	qcom_camss_ife_config config = {};
	config.version = QCOM_CAMSS_IFE_CONFIG_VERSION;
	config.sensor_delay = 2;
	config.flags = QCOM_CAMSS_IFE_CONFIG_WHITE_BALANCE | QCOM_CAMSS_IFE_CONFIG_CCM;
	config.wb_gain_q7[0] = std::clamp<int>(std::lround(awbGainR_ * 128), 0, 0xfff);
	config.wb_gain_q7[1] = std::clamp<int>(std::lround(awbGainG_ * 128), 0, 0xfff);
	config.wb_gain_q7[2] = config.wb_gain_q7[1];
	config.wb_gain_q7[3] = std::clamp<int>(std::lround(awbGainB_ * 128), 0, 0xfff);
	memcpy(config.ccm_q7, ccmQ7_, sizeof(config.ccm_q7));
	return config;
}

int QcomCameraData::transferIfe(qcom_camss_ife_config &config,
			      const V4L2Request *request, bool read)
{
	std::array<v4l2_ext_control, 2> control = {};
	struct v4l2_ext_controls controls = {};
	control[0].id = V4L2_CID_QCOM_CAMSS_IFE_CONFIG;
	control[0].size = sizeof(config);
	control[0].ptr = &config;
	control[1].id = V4L2_CID_QCOM_CAMSS_IFE_CROP;
	control[1].size = sizeof(activeScaler_);
	control[1].ptr = &activeScaler_;
	controls.which = request ? V4L2_CTRL_WHICH_REQUEST_VAL : V4L2_CTRL_WHICH_CUR_VAL;
	controls.count = request && !read && hasScalerCrop_ ? 2 : 1;
	controls.request_fd = request ? request->fd() : -1;
	controls.controls = control.data();
	return pix_->ioctl(read ? VIDIOC_G_EXT_CTRLS : VIDIOC_S_EXT_CTRLS, &controls);
}

int QcomCameraData::applyIfe(uint32_t sequence)
{
	auto config = ifeConfiguration();
	config.frame_sequence = sequence;
	config.sensor_delay = 0;
	return transferIfe(config, nullptr, false);
}

int QcomCameraData::queueFrameBuffer(FrameBuffer *buffer)
{
	if (failedBuffer_)
		return -ESHUTDOWN;

	auto [it, inserted] = frameContexts_.try_emplace(buffer);
	FrameContext &context = it->second;
	int ret;
	if (inserted) {
		std::vector<std::unique_ptr<V4L2Request>> requests;
		ret = media_->allocateRequests(1, &requests);
		if (ret) {
			frameContexts_.erase(it);
			return ret;
		}
		context.request = std::move(requests[0]);
	} else {
		ret = context.request->reinit();
		if (ret)
			return ret;
	}

	bool firingMainFlash = flashActive() && flashMode_ == controls::draft::FlashModeSingle;
	if (firingMainFlash && aeEnabled()) {
		const AeLimits limits = aeLimits();
		const float minIdx = aeExposureIndex(profile_, limits.minExposure * limits.minGain);
		const float maxIdx = aeExposureIndex(profile_, limits.maxExposure * limits.maxGain);
		const float flashIndex = preflashState_ == PreflashState::Settled
			? mainFlashIndex_
			: std::clamp(static_cast<float>(luxIndex_.value_or(280.0)) -
				     static_cast<float>(profile_.aeLuxLogScale * std::log10(9.0f)),
				     minIdx, maxIdx);
		const auto [exposure, gain] = allocateExposure(aeExposureForIndex(profile_, flashIndex), limits);
		aeExposure_ = exposure / lineDurationNs_;
		aeGain_ = gain;
	}

	auto [targetExposure, targetGain] = firingMainFlash
		? std::pair{ aeExposure_, aeGain_ }
		: quantizedExposureForFlicker(aeExposure_, aeGain_);
	int32_t exposure = std::clamp(static_cast<int32_t>(std::lround(targetExposure)),
				      exposureMin_, exposureMax_);
	int32_t frameLines = std::max(frameLengthLimits_[0], exposure + exposureMargin_);

	context.sensor = ControlList(sensor_->controls());
	context.sensor.set(V4L2_CID_EXPOSURE, exposure);
	context.sensor.set(V4L2_CID_ANALOGUE_GAIN, gainToCode(profile_, targetGain));
	context.sensor.set(V4L2_CID_VBLANK, frameLines - sensorHeight_);
	context.frameDurationLimits = { frameDurationUs(frameLengthLimits_[0]),
					frameDurationUs(frameLengthLimits_[1]) };
	context.autoExposure = autoExposure_;
	context.autoGain = autoGain_;
	context.flickerMode = flickerMode_;
	context.flickerPeriod = flickerPeriod_;
	context.flickerDetected = flickerMode_ == controls::AeFlickerModeAuto ? flickerDetected_ : 0;
	context.aeLocked = aeLocked_;
	context.exposureValue = aeEnabled() ? aeEvValue(aeEvStep_) : 0.0f;
	if (!aeEnabled()) {
		context.aeState = controls::AeStateIdle;
	} else if (preflashState_ == PreflashState::EnterSkip || preflashState_ == PreflashState::Settling) {
		context.aeState = controls::AeStateSearching;
	} else if (preflashState_ == PreflashState::Settled) {
		context.aeState = controls::AeStateConverged;
	} else {
		context.aeState = (aeLocked_ || aeSettled_) ? controls::AeStateConverged
							     : controls::AeStateSearching;
	}
	context.flashMode = firingMainFlash ? controls::draft::FlashModeSingle : flashMode_;
	context.precaptureTrigger = precaptureTrigger_;
	context.oisMode = oisMode_;
	context.afMetering = afMetering_;
	context.afWindows = afWindows_;
	context.testPatternMode = testPatternMode_;
	precaptureTrigger_ = controls::draft::AePrecaptureTriggerIdle;
	if (!flashActive())
		context.flashState = controls::draft::FlashStateUnavailable;
	else
		context.flashState = controls::draft::FlashStateReady;
	ret = sensor_->device()->setControls(&context.sensor, context.request.get());
	if (ret) {
		if (firingMainFlash && flash_->isTorchOn())
			flash_->turnOff();
		return ret;
	}
	qcom_camss_ife_config config = ifeConfiguration();
	context.ife.red = config.wb_gain_q7[0] / 128.0;
	context.ife.green = config.wb_gain_q7[1] / 128.0;
	context.ife.blue = config.wb_gain_q7[3] / 128.0;
	context.ife.cct = colourTemperature_;
	context.ife.awbEnabled = awbEnabled_;
	context.ife.awbLocked = awbLocked_;
	context.ife.awbMode = awbMode_;
	if (hasScalerCrop_)
		context.scalerCrop = scalerCropRectangle();
	for (unsigned int i = 0; i < context.ife.ccm.size(); i++)
		context.ife.ccm[i] = config.ccm_q7[i] / 128.0f;
	ret = transferIfe(config, context.request.get(), false);
	if (ret) {
		if (firingMainFlash && flash_->isTorchOn())
			flash_->turnOff();
		return ret;
	}
	ret = video_->queueBuffer(buffer, context.request.get());
	if (ret) {
		if (firingMainFlash && flash_->isTorchOn())
			flash_->turnOff();
		return ret;
	}
	const bool wasStreaming = videoStarted_;
	bool frameStartArmedForRequest = false;
	if (firingMainFlash) {
		cancelFlashStrobe(true);
		if (flash_->isTorchOn())
			flash_->setTorch(false);
		if (wasStreaming && pix_ && pix_->isOpen())
			frameStartArmedForRequest = (pix_->setFrameStartEnabled(true) == 0);
	}
	ret = context.request->queue();
	if (!ret && !videoStarted_) {
		ret = video_->streamOn();
		if (!ret) {
			videoStarted_ = true;
			if (rawPendingStart_ && rawVideo_ && !rawStarted_) {
				ret = rawVideo_->streamOn();
				if (!ret) {
					rawStarted_ = true;
					rawPendingStart_ = false;
				}
			}
		}
	}
	if (ret) {
		LOG(QcomPipeline, Error) << "Failed to queue IFE request: " << ret;
		if (frameStartArmedForRequest && !flashStrobe_.armed && !flashStrobe_.active &&
		    pix_ && pix_->isOpen())
			pix_->setFrameStartEnabled(false);
		if (firingMainFlash && flash_->isTorchOn())
			flash_->turnOff();
		/* The pipeline base class cancels the request that returns an error. */
		if (rawVideo_ && (rawStarted_ || rawPendingStart_)) {
			rawVideo_->streamOff();
			rawStarted_ = false;
			rawPendingStart_ = false;
		}
		failedBuffer_ = buffer;
		int cancel = video_->streamOff();
		failedBuffer_ = nullptr;
		if (cancel)
			LOG(QcomPipeline, Error) << "Failed to cancel queued buffers: " << cancel;
		else
			videoStarted_ = false;
		return ret;
	}
	if (firingMainFlash) {
		flashMode_ = controls::draft::FlashModeOff;
		preflashState_ = PreflashState::Idle;

		const int64_t estFrameDurUs = std::max<int64_t>(
			frameDurationUs(frameLines),
			static_cast<int64_t>(frameDurationNs_ / 1000));
		const int32_t strobeTimeoutUs = std::clamp<int32_t>(
			static_cast<int32_t>(estFrameDurUs * 2 + 20000),
			50000, 250000);

		bool keepFrameStartEnabled = false;
		bool handledImmediate = false;
		if (wasStreaming && frameStartArmedForRequest) {
			uint32_t nextReqSeq = 0;
			uint32_t nextSofSeq = 0;
			const int reqRet = video_->ioctl(VIDIOC_QCOM_CAMSS_GET_REQUEST_SEQUENCE, &nextReqSeq);
			const int sofRet = video_->ioctl(VIDIOC_QCOM_CAMSS_GET_FRAME_SEQUENCE, &nextSofSeq);
			if (!reqRet && !sofRet && nextReqSeq >= 2) {
				const uint32_t targetSeq = nextReqSeq - 1;
				const uint32_t fireSof = targetSeq - 1;
				const uint32_t stopSof = targetSeq + 1;
				lastStrobeSequence_ = targetSeq;

				if (static_cast<int32_t>(nextSofSeq - fireSof) <= 0) {
					flashStrobe_ = {
						true,
						false,
						fireSof,
						stopSof,
						strobeTimeoutUs,
						buffer,
					};
					keepFrameStartEnabled = true;
					LOG(QcomPipeline, Debug)
						<< "Armed SOF flash strobe: target=" << targetSeq
						<< " fireSof=" << fireSof << " stopSof=" << stopSof
						<< " nextSof=" << nextSofSeq
						<< " timeoutUs=" << strobeTimeoutUs;
				} else {
					handledImmediate = true;
					if (flash_->triggerFlash(strobeTimeoutUs)) {
						context.flashState = controls::draft::FlashStateFlashFired;
						if (static_cast<int32_t>(nextSofSeq - stopSof) <= 0) {
							flashStrobe_ = {
								false,
								true,
								fireSof,
								stopSof,
								strobeTimeoutUs,
								buffer,
							};
							keepFrameStartEnabled = true;
							LOG(QcomPipeline, Debug)
								<< "Fired immediate flash strobe with SOF stop: target="
								<< targetSeq << " stopSof=" << stopSof
								<< " nextSof=" << nextSofSeq
								<< " timeoutUs=" << strobeTimeoutUs;
						}
					}
				}
			}
		}

		if (!keepFrameStartEnabled && frameStartArmedForRequest && pix_ && pix_->isOpen())
			pix_->setFrameStartEnabled(false);

		if (!keepFrameStartEnabled && !handledImmediate &&
		    flash_->triggerFlash(strobeTimeoutUs))
			context.flashState = controls::draft::FlashStateFlashFired;
	}
	return 0;
}

int QcomCameraData::queueRawBuffer(FrameBuffer *buffer, bool pixQueued)
{
	if (!rawVideo_ || failedRawBuffer_)
		return -ESHUTDOWN;

	if (!pixConfigured_) {
		int32_t exposure = std::clamp(static_cast<int32_t>(std::lround(aeExposure_)),
					      exposureMin_, exposureMax_);
		int32_t frameLines = std::max(frameLengthLimits_[0], exposure + exposureMargin_);
		ControlList sensorCtrls(sensor_->controls());
		sensorCtrls.set(V4L2_CID_EXPOSURE, exposure);
		sensorCtrls.set(V4L2_CID_ANALOGUE_GAIN, gainToCode(profile_, aeGain_));
		sensorCtrls.set(V4L2_CID_VBLANK, frameLines - sensorHeight_);
		int ret = sensor_->device()->setControls(&sensorCtrls);
		if (ret)
			return ret;
	}

	int ret = rawVideo_->queueBuffer(buffer);
	if (!ret && !rawStarted_) {
		if (!pixConfigured_ || videoStarted_) {
			ret = rawVideo_->streamOn();
			if (!ret)
				rawStarted_ = true;
		} else {
			/* Keep PIX streamOn before RDI streamOn as required by CAMSS. */
			rawPendingStart_ = true;
		}
	}
	if (ret) {
		LOG(QcomPipeline, Error) << "Failed to queue RDI RAW buffer: " << ret;
		failedRawBuffer_ = buffer;
		rawVideo_->streamOff();
		failedRawBuffer_ = nullptr;
		rawStarted_ = false;
		rawPendingStart_ = false;
		if (pixQueued) {
			failedBuffer_ = buffer->request()->findBuffer(&stream_);
			video_->streamOff();
			failedBuffer_ = nullptr;
			videoStarted_ = false;
		}
		return ret;
	}
	return 0;
}

int QcomCameraData::completeIfe(FrameBuffer *buffer, uint32_t sequence)
{
	auto it = frameContexts_.find(buffer);
	if (it == frameContexts_.end())
		return -ENOENT;
	FrameContext &context = it->second;
	qcom_camss_ife_config config = {};
	int ret = transferIfe(config, context.request.get(), true);
	if (ret)
		return ret;
	if (config.frame_sequence != sequence || !config.sensor_timestamp || !config.frame_duration_us)
		return -EIO;
	context.frameDuration = config.frame_duration_us;
	frameDurationNs_ = context.frameDuration * 1000;
	LOG(QcomPipeline, Debug) << "IFE request frame " << sequence << " gains "
		<< context.ife.red << " " << context.ife.green << " " << context.ife.blue
		<< " CCT " << context.ife.cct << " AWB " << context.ife.awbEnabled;
	/* V4L2 and IFE use MONOTONIC, while SensorTimestamp includes suspend time. */
	int64_t offset = boottimeOffsetNs();
	if (offset < 0)
		return static_cast<int>(offset);
	/*
	 * CAMIF SOF is latched when row-0 readout begins (exposure end);
	 * subtract applied integration time to report first-row exposure start.
	 */
	uint64_t exposureNs = 0;
	if (context.sensor.contains(V4L2_CID_EXPOSURE)) {
		int32_t lines = context.sensor.get(V4L2_CID_EXPOSURE).get<int32_t>();
		exposureNs = static_cast<uint64_t>(std::max<int64_t>(0, std::llround(lines * lineDurationNs_)));
	}
	uint64_t boottimeSofNs = config.sensor_timestamp + static_cast<uint64_t>(offset);
	uint64_t exposureStartNs = boottimeSofNs > exposureNs ? boottimeSofNs - exposureNs : 0;
	buffer->request()->_d()->metadata().set(controls::SensorTimestamp, exposureStartNs);
	return 0;
}


int QcomCameraData::setOisMode(int32_t mode)
{
	V4L2Subdevice *ois = sensor_->ois();
	const ControlInfoMap &oisCtrls = ois->controls();
	ControlList controls(oisCtrls);
	const bool enable = (mode == controls::draft::OpticalImageStabilizationModeOn);
	if (oisCtrls.count(kLc898124ep1CidOisMode)) {
		/* Use Still mode for full-resolution capture and Pan/Tilt for video. */
		const bool isStill = (configuredSensorSize_ == profile_.fullInputSize);
		controls.set(kLc898124ep1CidOisMode,
			     isStill ? kLc898124ep1ModeStill
				     : kLc898124ep1ModeMoviePanTilt);
	}
	controls.set(V4L2_CID_IMAGE_STABILIZATION, enable ? 1 : 0);
	int ret = ois->setControls(&controls);
	if (ret) {
		LOG(QcomPipeline, Error) << "Failed to set OIS mode: " << ret;
		return ret < 0 ? ret : -EIO;
	}

	oisMode_ = mode;
	return 0;
}

std::pair<double, double> QcomCameraData::quantizedExposureForFlicker(double exposure, double gain) const
{
	const int32_t periodUs = activeFlickerPeriod();
	if (!autoExposure_ || !periodUs)
		return { exposure, gain };

	double period = periodUs * 1000.0 / lineDurationNs_;
	if (exposure < period || exposureMax_ < period)
		return { exposure, gain };

	double maxPeriods = std::floor(exposureMax_ / period);
	double periods = std::clamp(std::round(exposure / period), 1.0, maxPeriods);
	double quantized = std::clamp(std::round(periods * period),
				      static_cast<double>(exposureMin_),
				      static_cast<double>(exposureMax_));
	double adjustedGain = autoGain_
		? std::clamp(gain * exposure / quantized, gainMin_, gainMax_)
		: gain;
	return { quantized, adjustedGain };
}

int64_t QcomCameraData::frameDurationUs(int32_t lines) const
{
	return std::llround(lines * lineDurationNs_ / 1000.0);
}

void QcomCameraData::setFrameDurationLimits(std::span<const int64_t, 2> durations)
{
	const int64_t minDuration = frameDurationUs(minFrameLines_);
	const int64_t maxDuration = frameDurationUs(maxFrameLines_);
	auto toLines = [this, minDuration, maxDuration](int64_t duration) {
		duration = std::clamp(duration, minDuration, maxDuration);
		return std::clamp(static_cast<int32_t>(std::llround(duration * 1000.0 / lineDurationNs_)),
				  minFrameLines_, maxFrameLines_);
	};
	/* Keep unrequested high-speed modes at 60 fps until 120 fps is requested. */
	if (durations[0] <= 0 && durations[1] <= 0) {
		int32_t def = toLines(std::max<int64_t>(16667, minDuration));
		frameLengthLimits_ = { def, def };
		exposureMax_ = def - exposureMargin_;
		return;
	}
	int32_t min = toLines(durations[0]);
	int32_t max = std::max(min, toLines(durations[1]));
	frameLengthLimits_ = { min, max };
	exposureMax_ = max - exposureMargin_;
}

void QcomCameraData::resetTestPattern()
{
	if (sensor_->testPatternModes().empty())
		return;

	int ret = sensor_->setTestPatternMode(controls::draft::TestPatternModeOff);
	if (ret)
		LOG(QcomPipeline, Warning) << "Failed to disable sensor test pattern: " << ret;
	else
		testPatternMode_ = controls::draft::TestPatternModeOff;
}

int QcomCameraData::processControls(const ControlList &controls)
{
	if (auto limits = controls.get(controls::FrameDurationLimits))
		setFrameDurationLimits(*limits);
	if (auto mode = controls.get(controls::AeFlickerMode)) {
		if (*mode == controls::AeFlickerModeOff || *mode == controls::AeFlickerModeManual ||
		    *mode == controls::AeFlickerModeAuto) {
			if (*mode != flickerMode_) {
				flickerMode_ = *mode;
				flickerDetector_.reset();
				flickerDetected_ = 0;
			}
		} else {
			LOG(QcomPipeline, Warning) << "Ignoring unsupported AeFlickerMode " << *mode;
		}
	}
	if (auto period = controls.get(controls::AeFlickerPeriod))
		flickerPeriod_ = std::clamp(*period, 0, 1000000);
	if (auto mode = controls.get(controls::draft::TestPatternMode)) {
		int ret = sensor_->setTestPatternMode(static_cast<controls::draft::TestPatternModeEnum>(*mode));
		if (ret)
			return ret < 0 ? ret : -EIO;
		if (testPatternMode_ != *mode) {
			testPatternMode_ = *mode;
			if (pixConfigured_) {
				syncAbf(true);
				syncGtm(true);
				syncLsc(true);
			}
		}
	}
	bool afWindowUpdated = false;
	if (auto metering = controls.get(controls::AfMetering)) {
		if (*metering == controls::AfMeteringAuto ||
		    *metering == controls::AfMeteringWindows) {
			afMetering_ = *metering;
			afWindowUpdated = true;
		} else {
			LOG(QcomPipeline, Warning) << "Ignoring unsupported AfMetering " << *metering;
		}
	}
	if (auto windows = controls.get(controls::AfWindows)) {
		afWindows_.assign(windows->begin(), windows->end());
		afWindowUpdated = true;
	}
	bool autoExposure = autoExposure_;
	bool autoGain = autoGain_;
	if (auto enable = controls.get(controls::AeEnable))
		autoExposure = autoGain = *enable;
	if (auto mode = controls.get(controls::ExposureTimeMode))
		autoExposure = *mode == controls::ExposureTimeModeAuto;
	if (auto mode = controls.get(controls::AnalogueGainMode))
		autoGain = *mode == controls::AnalogueGainModeAuto;

	bool resumeAuto = (autoExposure || autoGain) && !aeEnabled();
	if (autoExposure != autoExposure_ || autoGain != autoGain_) {
		autoExposure_ = autoExposure;
		autoGain_ = autoGain;
		aeMotion_.reset();
		aeSettled_ = false;
	}
	if (!autoExposure_) {
		if (auto exposure = controls.get(controls::ExposureTime))
			aeExposure_ = std::clamp(*exposure * 1000.0 / lineDurationNs_,
						static_cast<double>(exposureMin_),
						static_cast<double>(exposureMax_));
	}
	if (!autoGain_) {
		if (auto gain = controls.get(controls::AnalogueGain)) {
			aeGain_ = std::clamp(static_cast<double>(*gain), gainMin_, gainMax_);
			if (pixConfigured_)
				syncAbf(false);
		}
	}
	if (resumeAuto && aeLocked_) {
		const int32_t expLines = std::lround(aeExposure_);
		const int32_t gainCode = gainToCode(profile_, aeGain_);
		const double total = expLines * lineDurationNs_ * gainFromCode(profile_, gainCode);
		lockedIndex_ = aeExposureIndex(profile_, total);
		lockedEvStep_ = aeEvStep_;
	}

	if (controls.contains(controls::draft::AeLock.id())) {
		bool lock = *controls.get(controls::draft::AeLock);
		if (lock != aeLocked_) {
			aeLocked_ = lock;
			aeMotion_.reset();
			if (aeLocked_) {
				int32_t expLines = std::lround(aeExposure_);
				int32_t gainCode = gainToCode(profile_, aeGain_);
				double total = expLines * lineDurationNs_ * gainFromCode(profile_, gainCode);
				lockedIndex_ = aeExposureIndex(profile_, total);
				lockedEvStep_ = aeEvStep_;
				LOG(QcomPipeline, Debug) << "AEC locked at EV " << aeEvValue(lockedEvStep_)
							 << " index " << lockedIndex_;
			} else {
				LOG(QcomPipeline, Debug) << "AEC unlocked";
			}
		}
	}

	if (aeEnabled() && controls.contains(controls::ExposureValue.id()))
		aeEvStep_ = aeEvStep(*controls.get(controls::ExposureValue));

	if (flashActive()) {
		if (controls.contains(controls::draft::FlashMode.id())) {
			int32_t mode = *controls.get(controls::draft::FlashMode);
			if (mode != controls::draft::FlashModeOff &&
			    mode != controls::draft::FlashModeSingle &&
			    mode != controls::draft::FlashModeTorch) {
				LOG(QcomPipeline, Warning) << "Ignoring unsupported FlashMode " << mode;
			} else {
				if ((flashStrobe_.armed || flashStrobe_.active) &&
				    mode != controls::draft::FlashModeSingle)
					cancelFlashStrobe(true);
				const bool preflashLighting =
					preflashState_ == PreflashState::EnterSkip ||
					preflashState_ == PreflashState::Settling;
				if (mode == controls::draft::FlashModeTorch &&
				    !flash_->isTorchOn() && !flash_->setTorch(true))
					return -EIO;
				if (mode == controls::draft::FlashModeOff && !preflashLighting &&
				    flash_->isTorchOn() && !flash_->setTorch(false))
					return -EIO;
				flashMode_ = mode;
			}
		}

		if (controls.contains(controls::draft::AePrecaptureTrigger.id())) {
			int32_t trigger = *controls.get(controls::draft::AePrecaptureTrigger);
			precaptureTrigger_ = trigger;
			if (trigger == controls::draft::AePrecaptureTriggerStart) {
				if (flashStrobe_.armed || flashStrobe_.active)
					cancelFlashStrobe(true);
				if (preflashState_ == PreflashState::Idle) {
					if (!flash_->setTorch(true))
						return -EIO;
					preflashState_ = PreflashState::EnterSkip;
					preflashSkipFrames_ = (sensor_->entity()->name().find("imx363") != std::string::npos) ? 3 : 2;
					preflashSettledFrames_ = 0;
					preflashFrameCounter_ = 0;
					LOG(QcomPipeline, Debug) << "Flash precapture started";
				}
			} else if (trigger == controls::draft::AePrecaptureTriggerCancel) {
				if (flashStrobe_.armed || flashStrobe_.active)
					cancelFlashStrobe(true);
				preflashState_ = PreflashState::Idle;
				if (flashMode_ != controls::draft::FlashModeTorch)
					flash_->turnOff();
				LOG(QcomPipeline, Debug) << "Flash precapture cancelled";
			}
		}
	}

	if (auto mode = controls.get(controls::draft::OpticalImageStabilizationMode);
	    hasOis_ && mode && *mode != oisMode_) {
		int ret = setOisMode(*mode);
		if (ret)
			return ret;
	}

	if (auto crop = controls.get(controls::ScalerCrop); hasScalerCrop_ && crop) {
		setScalerCrop(*crop);
		afWindowUpdated = true;
	}
	if (afWindowUpdated && pixConfigured_)
		syncBfRoi();

	bool awbEnableChanged = false;
	if (controls.contains(controls::AwbEnable.id())) {
		bool enabled = *controls.get(controls::AwbEnable);
		if (enabled != awbEnabled_) {
			awbEnabled_ = enabled;
			awbEnableChanged = true;
		}
	}
	bool awbModeChanged = false;
	if (auto mode = controls.get(controls::AwbMode); (qtiAwb_ || lgAwb_) && mode) {
		if (isSupportedAwbMode(*mode)) {
			if (*mode != awbMode_) {
				awbMode_ = *mode;
				awbModeChanged = true;
			}
		} else {
			LOG(QcomPipeline, Warning) << "Ignoring unsupported AwbMode " << *mode;
		}
	}
	if (awbEnableChanged || (awbEnabled_ && awbModeChanged)) {
		if (awbEnabled_) {
			if (auto preset = awbModePresetCct(awbMode_)) {
				applyAwbTemperature(*preset);
				awbLocked_ = true;
			} else {
				resetAwbProcessing();
			}
		} else {
			resetAwbProcessing();
		}
	}
	if (!awbEnabled_) {
		auto cct = controls.get(controls::ColourTemperature);
		if (cct)
			*cct = std::clamp(*cct, 1500, 12000);
		if (auto gains = controls.get(controls::ColourGains)) {
			setManualAwb((*gains)[0], (*gains)[1], cct);
		} else if (cct) {
			applyAwbTemperature(*cct);
		}
	}

	if (controls.contains(controls::draft::FaceDetectMode.id())) {
		int32_t mode = *controls.get(controls::draft::FaceDetectMode);
		if (mode != faceDetectMode_) {
			faceDetectMode_ = mode;
			if (faceDetectMode_ == controls::draft::FaceDetectModeOff) {
				fdEngine_.stop();
				hwFaces_.clear();
				externalFacesActive_ = false;
				fdFrameCounter_ = 0;
				faceRect_.reset();
				lgFaces_.clear();
				if (afEnabled_)
					updateAfWeights();
			}
		}
	}

	if (faceDetectMode_ != controls::draft::FaceDetectModeOff &&
	    controls.contains(controls::draft::FaceDetectFaceRectangles.id())) {
		externalFacesActive_ = true;
		hwFaces_.clear();
		fdEngine_.stop();
	} else if (faceDetectMode_ != controls::draft::FaceDetectModeOff &&
		   !externalFacesActive_ && !fdEngine_.isRunning()) {
		fdEngine_.start();
	}

	if (qtiAwb_ && faceDetectMode_ != controls::draft::FaceDetectModeOff &&
	    controls.contains(controls::draft::FaceDetectFaceRectangles.id())) {
		auto rects = controls.get(controls::draft::FaceDetectFaceRectangles);
		if (rects && !rects->empty()) {
			const Rectangle *primaryFace = nullptr;
			uint64_t maxArea = 0;
			for (const auto &r : *rects) {
				uint64_t area = static_cast<uint64_t>(r.width) * r.height;
				if (area > maxArea) {
					maxArea = area;
					primaryFace = &r;
				}
			}
			if (primaryFace && statsInputSize_.width > 0 && statsInputSize_.height > 0) {
				float invW = 1.0f / static_cast<float>(statsInputSize_.width);
				float invH = 1.0f / static_cast<float>(statsInputSize_.height);
				float nx = std::clamp(static_cast<float>(primaryFace->x) * invW, 0.0f, 1.0f);
				float ny = std::clamp(static_cast<float>(primaryFace->y) * invH, 0.0f, 1.0f);
				float nw = std::clamp(static_cast<float>(primaryFace->width) * invW, 0.0f, 1.0f - nx);
				float nh = std::clamp(static_cast<float>(primaryFace->height) * invH, 0.0f, 1.0f - ny);
				faceRect_ = QtiAwbFaceRectangle{ nx, ny, nw, nh };
			} else {
				faceRect_.reset();
			}
		} else {
			faceRect_.reset();
		}
	} else if (faceDetectMode_ == controls::draft::FaceDetectModeOff) {
		faceRect_.reset();
	}

	if (lgAwb_) {
		if (faceDetectMode_ != controls::draft::FaceDetectModeOff &&
		    controls.contains(controls::draft::FaceDetectFaceRectangles.id())) {
			auto rects = controls.get(controls::draft::FaceDetectFaceRectangles);
			lgFaces_.clear();
			if (rects) {
				for (const auto &r : *rects) {
					if (r.width > 0 && r.height > 0)
						lgFaces_.push_back({ static_cast<uint32_t>(std::max(0, r.x)),
								     static_cast<uint32_t>(std::max(0, r.y)),
								     static_cast<uint32_t>(r.width),
								     static_cast<uint32_t>(r.height) });
				}
			}
		} else if (faceDetectMode_ == controls::draft::FaceDetectModeOff) {
			lgFaces_.clear();
		}
	}

	if (afEnabled_ && controls.contains(controls::AfMode.id())) {
		int mode = *controls.get(controls::AfMode);
		if (mode != afMode_) {
			afSceneChange_.reset();
			afMode_ = mode;
			afPaused_ = false;
			afDeferredPause_ = false;
			afPauseState_ = controls::AfPauseStateRunning;
			afState_ = controls::AfStateIdle;
			afStage_ = AfStage::Idle;
			if (afMode_ == controls::AfModeManual)
				stopTofAssistIfActive();
			else if (tofAssistEligible())
				tofAssist_->ensureCalibrationAsync();
			if (afMode_ == controls::AfModeContinuous)
				startAfScan(statsTimestamp_);
		}
	}

	if (afEnabled_ && afMode_ == controls::AfModeManual &&
	    controls.contains(controls::LensPosition.id())) {
		refreshAfModel();
		double position = *controls.get(controls::LensPosition);
		int ret = setLensPosition(lensPositionToCode(position));
		if (ret)
			return ret;
	}

	if (afEnabled_ && afMode_ == controls::AfModeAuto &&
	    controls.contains(controls::AfTrigger.id())) {
		int trigger = *controls.get(controls::AfTrigger);
		if (trigger == controls::AfTriggerStart &&
		    (afStage_ == AfStage::Idle || afWindowUpdated)) {
			startAfScan(statsTimestamp_);
		}
		else if (trigger == controls::AfTriggerCancel) {
			stopTofAssistIfActive();
			afState_ = controls::AfStateIdle;
			afStage_ = AfStage::Restore;
			afStep_ = afModel_->afCodeToStep(afOriginalPosition_);
			int ret = startAfMove(afStep_);
			if (ret)
				return ret;
		}
	}

	if (afEnabled_ && afMode_ == controls::AfModeContinuous &&
	    controls.contains(controls::AfPause.id())) {
		int pause = *controls.get(controls::AfPause);
		if (pause == controls::AfPauseResume) {
			afPaused_ = false;
			afDeferredPause_ = false;
			afPauseState_ = controls::AfPauseStateRunning;
		} else if (afStage_ == AfStage::Idle ||
			   pause == controls::AfPauseImmediate) {
			if (pause == controls::AfPauseImmediate)
				stopTofAssistIfActive();
			afPaused_ = true;
			afDeferredPause_ = false;
			afPauseState_ = controls::AfPauseStatePaused;
		} else {
			afDeferredPause_ = true;
			afPauseState_ = controls::AfPauseStatePausing;
		}
	}

	return recordFrameState();
}

void QcomCameraData::updateMetadata(Request *request, uint32_t sequence)
{
	ControlList &metadata = request->_d()->metadata();
	const FrameContext &context = frameContexts_.at(request->findBuffer(&stream_));
	const ControlList &applied = context.sensor;

	if (applied.contains(V4L2_CID_EXPOSURE)) {
		int32_t lines = applied.get(V4L2_CID_EXPOSURE).get<int32_t>();
		int32_t us = static_cast<int32_t>(lines * lineDurationNs_ / 1000.0);
		metadata.set(controls::ExposureTime, us);
	}
	metadata.set(controls::FrameDuration, context.frameDuration);
	if (hasScalerCrop_)
		metadata.set(controls::ScalerCrop, context.scalerCrop);
	metadata.set(controls::FrameDurationLimits, context.frameDurationLimits);

	if (applied.contains(V4L2_CID_ANALOGUE_GAIN)) {
		int32_t gain = applied.get(V4L2_CID_ANALOGUE_GAIN).get<int32_t>();
		metadata.set(controls::AnalogueGain,
			     static_cast<float>(gainFromCode(profile_, gain)));
	}

	const IfeState &appliedIfe = frameContexts_.at(request->findBuffer(&stream_)).ife;
	double green = appliedIfe.green > 1e-6 ? appliedIfe.green : 1.0;
	metadata.set(controls::ColourGains,
		     { static_cast<float>(appliedIfe.red / green),
		       static_cast<float>(appliedIfe.blue / green) });
	metadata.set(controls::DigitalGain, static_cast<float>(appliedIfe.green));
	metadata.set(controls::ColourTemperature,
		     static_cast<int32_t>(std::lround(appliedIfe.cct)));
	metadata.set(controls::ColourCorrectionMatrix,
		     std::span<const float, 9>(appliedIfe.ccm));
	metadata.set(controls::AwbEnable, appliedIfe.awbEnabled);
	if (qtiAwb_ || lgAwb_)
		metadata.set(controls::AwbMode, appliedIfe.awbMode);
	if (appliedIfe.awbEnabled)
		metadata.set(controls::AwbLocked, appliedIfe.awbLocked);
	if (luxIndex_)
		metadata.set(controls::Lux, estimateLux());

	if (afEnabled_) {
		auto it = frameStates_.upper_bound(sequence);
		if (it != frameStates_.begin()) {
			const FrameState &state = std::prev(it)->second;
			metadata.set(controls::AfMode, state.afMode);
			metadata.set(controls::AfState, state.afState);
			metadata.set(controls::AfPauseState, state.afPauseState);
			metadata.set(controls::LensPosition, state.lensPosition);
		} else {
			LOG(QcomPipeline, Debug) << "Missing AF state for frame " << sequence;
		}
		metadata.set(controls::AfMetering, context.afMetering);
		if (!context.afWindows.empty())
			metadata.set(controls::AfWindows, std::span<const Rectangle>(context.afWindows));
	}
	if (!sensor_->testPatternModes().empty())
		metadata.set(controls::draft::TestPatternMode, context.testPatternMode);

	metadata.set(controls::AeEnable, context.autoExposure || context.autoGain);
	metadata.set(controls::ExposureTimeMode, context.autoExposure ? controls::ExposureTimeModeAuto
								     : controls::ExposureTimeModeManual);
	metadata.set(controls::AnalogueGainMode, context.autoGain ? controls::AnalogueGainModeAuto
								 : controls::AnalogueGainModeManual);
	metadata.set(controls::draft::AeLock, context.aeLocked);
	metadata.set(controls::ExposureValue, context.exposureValue);
	metadata.set(controls::AeState, context.aeState);
	metadata.set(controls::AeFlickerMode, context.flickerMode);
	metadata.set(controls::AeFlickerPeriod, context.flickerPeriod);
	if (context.flickerMode == controls::AeFlickerModeAuto)
		metadata.set(controls::AeFlickerDetected, context.flickerDetected);
	metadata.set(controls::draft::FlashMode, context.flashMode);
	metadata.set(controls::draft::FlashState, context.flashState);
	metadata.set(controls::draft::AePrecaptureTrigger, context.precaptureTrigger);
	if (hasOis_)
		metadata.set(controls::draft::OpticalImageStabilizationMode, context.oisMode);
	if (lastStatsSequence_ != UINT32_MAX &&
	    (lastStatsSequence_ == sequence ||
	     qcom::inputSequence(lastStatsSequence_) == sequence))
		metadata.set(controls::FocusFoM,
		     static_cast<int32_t>(std::clamp(focusScore() / 1000.0,
						     0.0, 2147483647.0)));

	if ((qtiAwb_ || lgAwb_) && faceDetectMode_ != controls::draft::FaceDetectModeOff) {
		metadata.set(controls::draft::FaceDetectMode, faceDetectMode_);
		if (!externalFacesActive_) {
			if (!hwFaces_.empty()) {
				std::vector<Rectangle> rects;
				std::vector<uint8_t> scores;
				rects.reserve(hwFaces_.size());
				scores.reserve(hwFaces_.size());
				for (const auto &f : hwFaces_) {
					rects.push_back(f.rect);
					scores.push_back(f.score);
				}
				metadata.set(controls::draft::FaceDetectFaceRectangles, std::span<const Rectangle>(rects));
				metadata.set(controls::draft::FaceDetectFaceScores, std::span<const uint8_t>(scores));
			}
		} else if (qtiAwb_) {
			if (faceRect_ && reportedFaceScore_ > 0) {
				Rectangle r(
					static_cast<int32_t>(std::round(faceRect_->x * statsInputSize_.width)),
					static_cast<int32_t>(std::round(faceRect_->y * statsInputSize_.height)),
					static_cast<int32_t>(std::round(faceRect_->width * statsInputSize_.width)),
					static_cast<int32_t>(std::round(faceRect_->height * statsInputSize_.height)));
				metadata.set(controls::draft::FaceDetectFaceRectangles, std::span<const Rectangle>(&r, 1));
				metadata.set(controls::draft::FaceDetectFaceScores, std::span<const uint8_t>(&reportedFaceScore_, 1));
			}
		} else if (lgAwb_) {
			if (!lgFaces_.empty() && reportedFaceScore_ > 0) {
				std::vector<Rectangle> rects;
				std::vector<uint8_t> scores;
				for (const auto &f : lgFaces_) {
					rects.emplace_back(f.x, f.y, f.width, f.height);
					scores.push_back(reportedFaceScore_);
				}
				metadata.set(controls::draft::FaceDetectFaceRectangles, std::span<const Rectangle>(rects));
				metadata.set(controls::draft::FaceDetectFaceScores, std::span<const uint8_t>(scores));
			}
		}
	}
}

void QcomCameraData::cancelFlashStrobe(bool turnOffHardware)
{
	flashStrobe_ = {};
	if (pix_ && pix_->isOpen())
		pix_->setFrameStartEnabled(false);
	if (turnOffHardware && flashActive() && flash_->isStrobeActive())
		flash_->stopStrobe();
}

void QcomCameraData::onFrameStart(uint32_t sequence)
{
	if (!flashActive() || (!flashStrobe_.armed && !flashStrobe_.active)) {
		if (pix_ && pix_->isOpen())
			pix_->setFrameStartEnabled(false);
		return;
	}

	if (flashStrobe_.armed &&
	    static_cast<int32_t>(sequence - flashStrobe_.fireSof) >= 0) {
		flashStrobe_.armed = false;
		if (static_cast<int32_t>(sequence - flashStrobe_.stopSof) < 0 &&
		    flash_->triggerFlash(flashStrobe_.timeoutUs)) {
			flashStrobe_.active = true;
			if (flashStrobe_.targetBuffer) {
				auto it = frameContexts_.find(flashStrobe_.targetBuffer);
				if (it != frameContexts_.end())
					it->second.flashState = controls::draft::FlashStateFlashFired;
			}
			LOG(QcomPipeline, Debug)
				<< "Fired SOF flash strobe at sof=" << sequence
				<< " stopSof=" << flashStrobe_.stopSof
				<< " timeoutUs=" << flashStrobe_.timeoutUs;
		} else {
			cancelFlashStrobe(false);
			return;
		}
	}

	if (flashStrobe_.active &&
	    static_cast<int32_t>(sequence - flashStrobe_.stopSof) >= 0) {
		flash_->stopStrobe();
		flashStrobe_ = {};
		if (pix_ && pix_->isOpen())
			pix_->setFrameStartEnabled(false);
		LOG(QcomPipeline, Debug)
			<< "Stopped SOF flash strobe at sof=" << sequence;
	}
}

void QcomCameraData::imageBufferReady(FrameBuffer *buffer)
{
	if (buffer == failedBuffer_)
		return;

	if (flashStrobe_.targetBuffer == buffer)
		flashStrobe_.targetBuffer = nullptr;

	QcomPipelineHandler *pipe =
		static_cast<QcomPipelineHandler *>(this->pipe());
	Request *request = buffer->request();

	if (buffer->metadata().status != FrameMetadata::FrameSuccess &&
	    buffer->metadata().status != FrameMetadata::FrameCancelled) {
		pipe->completeBuffer(request, buffer);
		if (!request->hasPendingBuffers())
			pipe->completeRequest(request);
		return;
	}

	if (buffer->metadata().status == FrameMetadata::FrameCancelled) {
		pipe->completeBuffer(request, buffer);
		if (!request->hasPendingBuffers())
			pipe->completeRequest(request);
		return;
	}

	uint32_t sequence = qcom::inputSequence(buffer->metadata().sequence + video_->sequenceOffset().value_or(0));
	int ret = completeIfe(buffer, sequence);
	if (ret) {
		LOG(QcomPipeline, Error) << "IFE request verification for frame " << sequence
					 << " failed: " << ret;
		buffer->_d()->metadata().status = FrameMetadata::FrameError;
		pipe->completeBuffer(request, buffer);
		if (!request->hasPendingBuffers())
			pipe->completeRequest(request);
		return;
	}

	if (faceDetectMode_ != controls::draft::FaceDetectModeOff &&
	    !externalFacesActive_ && pixConfigured_) {
		if (!fdEngine_.isRunning())
			fdEngine_.start();

		if (fdEngine_.latestResults(hwFaces_)) {
			if (qtiAwb_) {
				if (!hwFaces_.empty() && statsInputSize_.width > 0 && statsInputSize_.height > 0) {
					const Rectangle &f = hwFaces_.front().rect;
					float invW = 1.0f / static_cast<float>(statsInputSize_.width);
					float invH = 1.0f / static_cast<float>(statsInputSize_.height);
					float nx = std::clamp(static_cast<float>(f.x) * invW, 0.0f, 1.0f);
					float ny = std::clamp(static_cast<float>(f.y) * invH, 0.0f, 1.0f);
					float nw = std::clamp(static_cast<float>(f.width) * invW, 0.0f, 1.0f - nx);
					float nh = std::clamp(static_cast<float>(f.height) * invH, 0.0f, 1.0f - ny);
					faceRect_ = QtiAwbFaceRectangle{ nx, ny, nw, nh };
				} else {
					faceRect_.reset();
				}
			}
			if (lgAwb_) {
				lgFaces_.clear();
				for (const auto &f : hwFaces_) {
					lgFaces_.push_back({ static_cast<uint32_t>(std::max(0, f.rect.x)),
							     static_cast<uint32_t>(std::max(0, f.rect.y)),
							     static_cast<uint32_t>(f.rect.width),
							     static_cast<uint32_t>(f.rect.height) });
				}
			}
			if (afEnabled_ && afMetering_ == controls::AfMeteringAuto && afWindows_.empty())
				updateAfWeights();
		}

		if (fdEngine_.isRunning() && (++fdFrameCounter_ % 3) == 1) {
			DmaSyncer fdSync(buffer->planes()[0].fd, DmaSyncer::SyncType::Read);
			MappedFrameBuffer mapped(buffer, MappedFrameBuffer::MapFlag::Read);
			if (mapped.isValid() && !mapped.planes().empty()) {
				const StreamConfiguration &cfg = stream_.configuration();
				const uint32_t srcW = cfg.size.width;
				const uint32_t srcH = cfg.size.height;
				const uint32_t srcStride = cfg.stride;
				if (mapped.planes()[0].size() >= static_cast<size_t>(srcStride) * srcH) {
					Rectangle fdCrop(
						activeScaler_.compose_width
							? static_cast<int>(std::lround(static_cast<double>(activeScaler_.left) * statsInputSize_.width / activeScaler_.compose_width))
							: 0,
						activeScaler_.compose_height
							? static_cast<int>(std::lround(static_cast<double>(activeScaler_.top) * statsInputSize_.height / activeScaler_.compose_height))
							: 0,
						activeScaler_.compose_width
							? static_cast<unsigned int>(std::lround(static_cast<double>(scalerOutput_.width) * statsInputSize_.width / activeScaler_.compose_width))
							: statsInputSize_.width,
						activeScaler_.compose_height
							? static_cast<unsigned int>(std::lround(static_cast<double>(scalerOutput_.height) * statsInputSize_.height / activeScaler_.compose_height))
							: statsInputSize_.height);
					fdEngine_.submitNv12(mapped.planes()[0].data(), srcW, srcH, srcStride,
							     fdCrop, statsInputSize_,
							     faceDetectMode_ == controls::draft::FaceDetectModeFull);
				}
			}
		}
	}

	fetchStats();
	updateMetadata(request, sequence);

	pipe->completeBuffer(request, buffer);
	if (!request->hasPendingBuffers())
		pipe->completeRequest(request);
}

void QcomCameraData::rawBufferReady(FrameBuffer *buffer)
{
	if (buffer == failedRawBuffer_)
		return;

	QcomPipelineHandler *pipe =
		static_cast<QcomPipelineHandler *>(this->pipe());
	Request *request = buffer->request();

	if (buffer->metadata().status == FrameMetadata::FrameSuccess &&
	    !request->findBuffer(&stream_)) {
		ControlList &metadata = request->_d()->metadata();
		int32_t exposure = std::clamp(static_cast<int32_t>(std::lround(aeExposure_)),
					      exposureMin_, exposureMax_);
		int64_t offset = boottimeOffsetNs();
		if (offset >= 0) {
			/* Raw WM_DONE timestamp is EOF (= SOF + readout); shift back to row-0 exposure start. */
			uint64_t boottimeEofNs = buffer->metadata().timestamp + static_cast<uint64_t>(offset);
			uint64_t readoutNs = static_cast<uint64_t>(
				std::max<int64_t>(0, std::llround(inputSize_.height * lineDurationNs_)));
			uint64_t exposureNs = static_cast<uint64_t>(
				std::max<int64_t>(0, std::llround(exposure * lineDurationNs_)));
			uint64_t totalShiftNs = readoutNs + exposureNs;
			uint64_t exposureStartNs = boottimeEofNs > totalShiftNs ? boottimeEofNs - totalShiftNs : 0;
			metadata.set(controls::SensorTimestamp, exposureStartNs);
		}
		metadata.set(controls::ExposureTime,
			     static_cast<int32_t>(exposure * lineDurationNs_ / 1000.0));
		metadata.set(controls::AnalogueGain, static_cast<float>(aeGain_));
		metadata.set(controls::FrameDuration, static_cast<int64_t>(frameDurationNs_ / 1000));
		metadata.set(controls::FrameDurationLimits,
			     { frameDurationUs(frameLengthLimits_[0]),
			       frameDurationUs(frameLengthLimits_[1]) });
	}

	pipe->completeBuffer(request, buffer);
	if (!request->hasPendingBuffers())
		pipe->completeRequest(request);
}


} /* namespace libcamera */
