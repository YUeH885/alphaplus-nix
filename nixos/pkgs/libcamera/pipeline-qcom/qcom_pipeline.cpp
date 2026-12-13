/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include "qcom_internal.h"

namespace libcamera {

LOG_DEFINE_CATEGORY(QcomPipeline)

CameraConfiguration::Status QcomCameraConfiguration::validate()
{
	Status status = Valid;

	pixIndex_.reset();
	rawIndex_.reset();

	if (config_.empty())
		return Invalid;

	Orientation requestedOrientation = orientation;
	transform_ = data_->sensor_->computeTransform(&orientation);
	if (orientation != requestedOrientation)
		status = Adjusted;

	std::vector<StreamConfiguration> kept;
	for (const StreamConfiguration &cfg : config_) {
		const bool raw = isRawPixelFormat(cfg.pixelFormat) && data_->rawVideo_ != nullptr;
		if (raw) {
			if (rawIndex_) {
				status = Adjusted;
				continue;
			}
			rawIndex_ = kept.size();
			kept.push_back(cfg);
		} else {
			if (pixIndex_) {
				status = Adjusted;
				continue;
			}
			pixIndex_ = kept.size();
			kept.push_back(cfg);
		}
	}
	if (kept.size() != config_.size()) {
		config_ = std::move(kept);
		status = Adjusted;
	}
	if (config_.empty())
		return Invalid;

	const SensorProfile &profile = data_->profile_;
	if (pixIndex_) {
		StreamConfiguration &cfg = config_[*pixIndex_];
		if (cfg.pixelFormat != formats::NV12) {
			cfg.pixelFormat = formats::NV12;
			status = Adjusted;
		}

		Size size = profile.defaultOutputSize;
		if (cfg.size.width && cfg.size.height) {
			std::span<const Size> sizes(profile.outputSizes, profile.outputSizeCount);
			size = closestSize(sizes, cfg.size);
		}
		if (cfg.size != size) {
			cfg.size = size;
			status = Adjusted;
		}

		if (cfg.bufferCount != kBufferCount) {
			cfg.bufferCount = kBufferCount;
			status = Adjusted;
		}
		const ColorSpace colorSpace = normalizePixColorSpace(cfg.colorSpace);
		if (cfg.colorSpace != colorSpace) {
			cfg.colorSpace = colorSpace;
			status = Adjusted;
		}

		auto it = data_->formatCache_.find(cfg.size);
		if (it == data_->formatCache_.end()) {
			LOG(QcomPipeline, Error)
				<< "VFE PIX does not support NV12 " << cfg.size;
			return Invalid;
		}

		cfg.stride = it->second.stride;
		cfg.frameSize = it->second.frameSize;
		sensorSize_ = selectPixInputSize(profile, data_->sensorModel_, cfg.size);
	}

	if (rawIndex_) {
		StreamConfiguration &cfg = config_[*rawIndex_];
		rawFormat_ = data_->rawFormatForTransform(transform_);
		if (!rawFormat_.isValid())
			return Invalid;
		if (cfg.pixelFormat != rawFormat_) {
			cfg.pixelFormat = rawFormat_;
			status = Adjusted;
		}

		Size rawSize;
		if (pixIndex_) {
			/* Concurrent RDI RAW taps the same CSID stream as PIX. */
			rawSize = sensorSize_;
		} else {
			rawSize = profile.fullInputSize;
			if (cfg.size.width && cfg.size.height) {
				std::span<const Size> rawSizes(profile.rawSizes, profile.rawSizeCount);
				rawSize = closestSize(rawSizes, cfg.size);
			}
			sensorSize_ = rawSize;
		}
		if (cfg.size != rawSize) {
			cfg.size = rawSize;
			status = Adjusted;
		}

		if (cfg.bufferCount != kBufferCount) {
			cfg.bufferCount = kBufferCount;
			status = Adjusted;
		}
		if (cfg.colorSpace != ColorSpace::Raw) {
			cfg.colorSpace = ColorSpace::Raw;
			status = Adjusted;
		}

		auto it = data_->rawFormatCache_.find(cfg.size);
		if (it == data_->rawFormatCache_.end()) {
			LOG(QcomPipeline, Error)
				<< "VFE RDI does not support RAW " << cfg.size;
			return Invalid;
		}

		cfg.stride = it->second.stride;
		cfg.frameSize = it->second.frameSize;
	}

	return status;
}

int QcomCameraData::findPath(MediaEntity *sensor, MediaEntity *target)
{
	path_.clear();
	links_.clear();

	std::map<MediaEntity *, std::pair<MediaEntity *, MediaLink *>> parents;
	std::deque<MediaEntity *> queue;

	parents[sensor] = { nullptr, nullptr };
	queue.push_back(sensor);

	while (!queue.empty()) {
		MediaEntity *entity = queue.front();
		queue.pop_front();

		for (const MediaPad *pad : entity->pads()) {
			if (!(pad->flags() & MEDIA_PAD_FL_SOURCE))
				continue;

			for (MediaLink *link : pad->links()) {
				MediaEntity *next = link->sink()->entity();
				if (parents.find(next) != parents.end())
					continue;

				parents[next] = { entity, link };
				if (next == target)
					break;
				queue.push_back(next);
			}
		}
	}

	if (parents.find(target) == parents.end())
		return -ENODEV;

	std::vector<MediaEntity *> entities;
	std::vector<MediaLink *> links;
	MediaEntity *entity = target;

	while (entity != sensor) {
		MediaEntity *previous = parents[entity].first;
		links.push_back(parents[entity].second);
		entities.push_back(entity);
		entity = previous;
	}

	std::reverse(entities.begin(), entities.end());
	std::reverse(links.begin(), links.end());

	path_.push_back(sensor);
	path_.insert(path_.end(), entities.begin(), entities.end());
	links_ = std::move(links);

	return 0;
}

PixelFormat QcomCameraData::rawFormatForTransform(Transform transform) const
{
	BayerFormat bayer(sensor_->bayerOrder(transform), 10, BayerFormat::Packing::CSI2);
	return bayer.toPixelFormat();
}

int QcomCameraData::bindVfeSlot(int slotIndex, MediaEntity *pixEntity,
				MediaEntity *videoEntity, MediaEntity *rdiEntity,
				MediaEntity *rawVideoEntity)
{
	if (boundSlot_ == slotIndex && pixEntity_ == pixEntity &&
	    pix_ && video_)
		return 0;

	if (!sensorEntity_ || !pixEntity || !videoEntity)
		return -ENODEV;

	int ret = findPath(sensorEntity_, pixEntity);
	if (ret < 0)
		return ret;

	MediaEntity *csidEntity = path_.size() >= 2 ? path_[path_.size() - 2] : nullptr;
	MediaLink *newRdiLink = nullptr;
	if (rdiEntity && csidEntity) {
		for (const MediaPad *pad : csidEntity->pads()) {
			if (!(pad->flags() & MEDIA_PAD_FL_SOURCE))
				continue;
			for (MediaLink *link : pad->links()) {
				if (link->sink()->entity() == rdiEntity) {
					newRdiLink = link;
					break;
				}
			}
			if (newRdiLink)
				break;
		}
	}

	auto newPix = std::make_unique<V4L2Subdevice>(pixEntity);
	auto newVideo = V4L2VideoDevice::fromEntityName(media_.get(), videoEntity->name());
	if (!newVideo)
		return -ENODEV;

	std::unique_ptr<V4L2VideoDevice> newRawVideo;
	if (newRdiLink && rawVideoEntity)
		newRawVideo = V4L2VideoDevice::fromEntityName(media_.get(), rawVideoEntity->name());

	newVideo->bufferReady.connect(this, &QcomCameraData::imageBufferReady);
	if (newRawVideo)
		newRawVideo->bufferReady.connect(this, &QcomCameraData::rawBufferReady);
	newPix->frameStart.connect(this, &QcomCameraData::onFrameStart);

	pixEntity_ = pixEntity;
	rdiEntity_ = newRawVideo ? rdiEntity : nullptr;
	rdiLink_ = newRawVideo ? newRdiLink : nullptr;
	pix_ = std::move(newPix);
	video_ = std::move(newVideo);
	rawVideo_ = std::move(newRawVideo);
	boundSlot_ = slotIndex;
	bfRoiProgrammed_ = false;
	programmedBfRoi_ = {};
	abfProgrammed_ = false;
	gtmProgrammed_ = false;
	lscProgrammed_ = false;
	return 0;
}

int QcomCameraData::setupLinks()
{
	MediaEntity *csidEntity = path_.size() >= 2 ? path_[path_.size() - 2] : nullptr;
	auto disableOtherLinks = [](const MediaPad *pad, MediaLink *keep) -> int {
		for (MediaLink *other : pad->links()) {
			if (other == keep ||
			    (other->flags() & MEDIA_LNK_FL_IMMUTABLE) ||
			    !(other->flags() & MEDIA_LNK_FL_ENABLED))
				continue;
			int ret = other->setEnabled(false);
			if (ret < 0)
				return ret;
		}
		return 0;
	};

	for (MediaLink *link : links_) {
		MediaEntity *srcEntity = link->source()->entity();
		MediaEntity *sinkEntity = link->sink()->entity();

		if (sinkEntity->function() == MEDIA_ENT_F_VID_MUX) {
			for (const MediaPad *pad : sinkEntity->pads()) {
				if (!(pad->flags() & MEDIA_PAD_FL_SINK))
					continue;
				int ret = disableOtherLinks(pad, link);
				if (ret < 0)
					return ret;
			}
		}

		if (srcEntity == csiphyEntity_) {
			int ret = disableOtherLinks(link->source(), link);
			if (ret < 0)
				return ret;
		}

		if (sinkEntity == csidEntity) {
			int ret = disableOtherLinks(link->sink(), link);
			if (ret < 0)
				return ret;
		}
	}

	if (csidEntity) {
		MediaLink *pixLink = (!links_.empty() && links_.back()->sink()->entity() == pixEntity_)
			? links_.back() : nullptr;
		for (const MediaPad *pad : csidEntity->pads()) {
			if (!(pad->flags() & MEDIA_PAD_FL_SOURCE))
				continue;
			for (MediaLink *other : pad->links()) {
				if ((other->flags() & MEDIA_LNK_FL_IMMUTABLE) ||
				    !(other->flags() & MEDIA_LNK_FL_ENABLED))
					continue;
				if ((pixConfigured_ && other == pixLink) ||
				    (rawConfigured_ && other == rdiLink_))
					continue;
				int ret = other->setEnabled(false);
				if (ret < 0)
					return ret;
			}
		}
	}

	for (MediaLink *link : links_) {
		if (link->sink()->entity() == pixEntity_ && !pixConfigured_)
			continue;
		if (link->flags() & MEDIA_LNK_FL_ENABLED)
			continue;

		int ret = link->setEnabled(true);
		if (ret < 0)
			return ret;
	}

	if (rawConfigured_ && rdiLink_ && !(rdiLink_->flags() & MEDIA_LNK_FL_ENABLED)) {
		int ret = rdiLink_->setEnabled(true);
		if (ret < 0)
			return ret;
	}

	return 0;
}

int QcomCameraData::teardownLinks()
{
	int ret = 0;
	if (rdiLink_ && !(rdiLink_->flags() & MEDIA_LNK_FL_IMMUTABLE) &&
	    (rdiLink_->flags() & MEDIA_LNK_FL_ENABLED)) {
		int err = rdiLink_->setEnabled(false);
		if (err < 0 && !ret)
			ret = err;
	}

	for (auto it = links_.rbegin(); it != links_.rend(); ++it) {
		MediaLink *link = *it;
		if ((link->flags() & MEDIA_LNK_FL_IMMUTABLE) ||
		    !(link->flags() & MEDIA_LNK_FL_ENABLED))
			continue;
		int err = link->setEnabled(false);
		if (err < 0 && !ret)
			ret = err;
	}
	return ret;
}

int QcomCameraData::init(MediaEntity *sensorEntity, MediaEntity *pixEntity,
			 MediaEntity *videoEntity, MediaEntity *rdiEntity,
			 MediaEntity *rawVideoEntity)
{
	int ret;

	sensorEntity_ = sensorEntity;
	sensor_ = CameraSensorFactoryBase::create(sensorEntity);
	if (!sensor_)
		return -ENODEV;

	sensorModel_ = sensorEntity->name().substr(0, sensorEntity->name().find(' '));

	lens_ = sensor_->focusLens();
	afEnabled_ = lens_ != nullptr;
	unsigned int cameraId;
	std::filesystem::path nvmem;
	if (afEnabled_ || profile_.awbConfiguration || profile_.lgAwbConfiguration) {
		ret = calibrationSource(sensor_->id(), &cameraId, &nvmem);
		if (ret)
			return ret;
	}
	if (afEnabled_) {
		ret = loadAfModel(cameraId, nvmem, &afModel_);
		if (ret)
			return ret;
		afPosition_ = afModel_->codeMin();
		afStep_ = afModel_->farStep();
		afOriginalPosition_ = afPosition_;
		afBestStep_ = afStep_;
		afFineEndStep_ = afModel_->nearStep();
		if (afModel_->cameraId() == 0)
			accelerometer_ = std::make_unique<SscAccelerometer>();
		LOG(QcomPipeline, Info)
			<< "Loaded LG camera ID " << afModel_->cameraId()
			<< " AF calibration from " << nvmem
			<< ": infinity " << afModel_->rawInfinityDac()
			<< ", macro " << afModel_->rawMacroDac()
			<< ", checksum " << utils::hex(afModel_->checksum());
	}

	if (profile_.awbConfiguration) {
		std::array<uint8_t, 16> block;
		ret = readFile(nvmem, 0, &block);
		if (ret) {
			LOG(QcomPipeline, Error) << "Failed to read AWB calibration from " << nvmem;
			return ret;
		}
		auto measured = imx520AwbCalibration(block);
		if (!measured) {
			LOG(QcomPipeline, Error) << "Invalid IMX520 AWB calibration checksum";
			return -EINVAL;
		}
		double grGbSum = 0.0;
		unsigned int grGbCount = 0;
		for (unsigned int i = 0; i < 2; ++i) {
			std::array<uint8_t, 8> sub;
			std::copy_n(block.begin() + i * 8, sub.size(), sub.begin());
			if (auto r = awbEepromRatios(sub); r && (*r)[2] > 0.5f && (*r)[2] < 1.5f) {
				grGbSum += (*r)[2];
				grGbCount++;
			}
		}
		if (grGbCount)
			grGbRatio_ = std::clamp(grGbSum / grGbCount, 0.85, 1.15);
		auto config = profile_.awbConfiguration();
		QtiAwbCalibration calibration;
		if (!calibration.configure(config.calibration, *measured)) {
			LOG(QcomPipeline, Error) << "Invalid IMX520 AWB illuminant calibration";
			return -EINVAL;
		}
		auto daylight = calibration.forCct(6500);
		auto incandescent = calibration.forCct(2850);
		LOG(QcomPipeline, Info) << "Loaded IMX520 AWB calibration from " << nvmem
			<< std::setprecision(9) << ": daylight " << daylight.rg << " " << daylight.bg
			<< ", incandescent " << incandescent.rg << " " << incandescent.bg
			<< ", Gr/Gb " << grGbRatio_;
		qtiAwb_ = std::make_unique<QtiAwbFront>(std::move(config), std::move(calibration));
	}

	if (profile_.lgAwbConfiguration) {
		auto offsets = profile_.lgAwbEepromOffsets();
		std::array<std::array<uint8_t, 8>, 2> blocks;
		for (unsigned int i = 0; i < blocks.size(); i++) {
			ret = readFile(nvmem, offsets[i], &blocks[i]);
			if (ret) {
				LOG(QcomPipeline, Error) << "Failed to read LG AWB calibration from " << nvmem;
				return ret;
			}
		}
		auto calibration = lgAwbEepromCalibration(blocks);
		if (!calibration) {
			LOG(QcomPipeline, Error) << "Invalid LG AWB calibration checksum";
			return -EINVAL;
		}
		double grGbSum = 0.0;
		unsigned int grGbCount = 0;
		for (const auto &blk : blocks) {
			if (auto r = awbEepromRatios(blk); r && (*r)[2] > 0.5f && (*r)[2] < 1.5f) {
				grGbSum += (*r)[2];
				grGbCount++;
			}
		}
		if (grGbCount)
			grGbRatio_ = std::clamp(grGbSum / grGbCount, 0.85, 1.15);
		awbCalibration_ = *calibration;
		auto config = profile_.lgAwbConfiguration();
		awbMinimumGrayCount_ = config.minimumGrayCount;
		awbCameraId_ = cameraId;
		lgAwb_ = std::make_unique<LgAwbPipeline>(config, *calibration, lgAwbDnnPolicies());
		awbInitialGains_ = LgAwbGain(config.gain).limit(config.gain.fallback);
		auto initial = lgAwb_->grayCore().colour().fromRgb(
			{ awbInitialGains_[1] / awbInitialGains_[0], awbInitialGains_[1] / awbInitialGains_[2] });
		awbInitialCct_ = lgAwbColourTemperature({ initial.x, initial.y });
		lgFlat_ = std::make_unique<LgAwbFlatInput>(profile_.lgAwbFlatConfiguration());
		LOG(QcomPipeline, Info) << "Loaded LG camera ID " << cameraId
			<< " AWB calibration from " << nvmem << std::setprecision(9)
			<< ": daylight " << calibration->measured[0].red << " " << calibration->measured[0].blue
			<< ", incandescent " << calibration->measured[1].red << " " << calibration->measured[1].blue
			<< ", Gr/Gb " << grGbRatio_
			<< ", valid " << calibration->valid[0] << " " << calibration->valid[1]
			<< ", minimum gray count " << awbMinimumGrayCount_;
	}

	if (profile_.lscEepromSpecs && profile_.lscEepromSpecCount && !nvmem.empty()) {
		lscCalibration_.tables.clear();
		for (std::size_t i = 0; i < profile_.lscEepromSpecCount; ++i) {
			const LscEepromSpec &spec = profile_.lscEepromSpecs[i];
			std::array<uint8_t, kLscEepromBlockBytes> block;
			if (readFile(nvmem, spec.offset, &block) != 0) {
				LOG(QcomPipeline, Warning)
					<< "Failed to read LSC EEPROM table at offset "
					<< utils::hex(spec.offset) << " from " << nvmem;
				continue;
			}
			auto table = parseEepromLscBlock(block, spec.cct);
			if (!table) {
				LOG(QcomPipeline, Warning)
					<< "Invalid LSC EEPROM checksum at offset "
					<< utils::hex(spec.offset) << " in " << nvmem;
				continue;
			}
			lscCalibration_.tables.push_back(std::move(*table));
		}
		std::sort(lscCalibration_.tables.begin(), lscCalibration_.tables.end(),
			  [](const LscTable &a, const LscTable &b) { return a.cct < b.cct; });
		if (!lscCalibration_.tables.empty()) {
			LOG(QcomPipeline, Info)
				<< "Loaded " << lscCalibration_.tables.size()
				<< " EEPROM LSC table(s) for " << sensorModel_
				<< " (corner R gain " << std::setprecision(3)
				<< lscCalibration_.tables.back().gains[0][0] << "x)";
		}
	}

	if (profile_.pdafEepromOffset && profile_.pdafModes && profile_.pdafModeCount &&
	    !nvmem.empty()) {
		std::array<uint8_t, PdafCalibration::kEepromBlockBytes> block;
		if (readFile(nvmem, profile_.pdafEepromOffset, &block) == 0) {
			pdafCalibration_ = PdafCalibration::parseEepromBlock(block);
			if (pdafCalibration_) {
				LOG(QcomPipeline, Info)
					<< "Loaded EEPROM PDAF calibration for " << sensorModel_
					<< " (checksum " << utils::hex(pdafCalibration_->checksum())
					<< ", center DCC " << std::setprecision(4)
					<< pdafCalibration_->sampleDcc(0.5, 0.5)
					<< ", q_shift " << pdafCalibration_->qShift() << ")";
			} else {
				LOG(QcomPipeline, Warning)
					<< "Invalid PDAF EEPROM calibration at offset "
					<< utils::hex(profile_.pdafEepromOffset) << " in " << nvmem;
			}
		} else {
			LOG(QcomPipeline, Warning)
				<< "Failed to read PDAF EEPROM calibration from " << nvmem;
		}
	}

	ret = bindVfeSlot(0, pixEntity, videoEntity, rdiEntity, rawVideoEntity);
	if (ret < 0) {
		LOG(QcomPipeline, Error) << "Failed to bind initial VFE slot: " << ret;
		return ret;
	}

	for (MediaEntity *entity : path_) {
		if (entity->name().starts_with("msm_csiphy")) {
			csiphyEntity_ = entity;
			break;
		}
	}

	ret = openCaptureDevices();
	if (ret < 0)
		return ret;
	auto closeDevices = utils::scope_exit{ [&]() { closeCaptureDevices(); } };

	if (!media_->supportsRequests()) {
		LOG(QcomPipeline, Error) << "CAMSS media requests are required";
		return -EOPNOTSUPP;
	}
	uint32_t sequence;
	ret = video_->ioctl(VIDIOC_QCOM_CAMSS_GET_FRAME_SEQUENCE, &sequence);
	if (ret) {
		LOG(QcomPipeline, Error) << "CAMSS frame sequence query failed: " << ret;
		return ret;
	}

	const V4L2PixelFormat nv12Fourcc = video_->toV4L2PixelFormat(formats::NV12);
	for (std::size_t i = 0; i < profile_.outputSizeCount; ++i) {
		V4L2DeviceFormat format;
		format.fourcc = nv12Fourcc;
		format.size = profile_.outputSizes[i];
		format.colorSpace = ColorSpace::Sycc;
		if (video_->tryFormat(&format) == 0 &&
		    format.fourcc == nv12Fourcc &&
		    format.size == profile_.outputSizes[i]) {
			formatCache_[profile_.outputSizes[i]] = {
				format.planes[0].bpl,
				format.planes[0].size,
			};
		}
	}
	if (formatCache_.empty()) {
		LOG(QcomPipeline, Error) << "VFE PIX does not support any configured NV12 size";
		return -EINVAL;
	}

	if (rawVideo_) {
		const PixelFormat rawFmt = rawFormatForTransform(Transform::Identity);
		const V4L2PixelFormat rawFourcc = rawVideo_->toV4L2PixelFormat(rawFmt);
		for (std::size_t i = 0; i < profile_.rawSizeCount; ++i) {
			V4L2DeviceFormat format;
			format.fourcc = rawFourcc;
			format.size = profile_.rawSizes[i];
			format.colorSpace = ColorSpace::Raw;
			if (rawVideo_->tryFormat(&format) == 0 &&
			    format.fourcc == rawFourcc &&
			    format.size == profile_.rawSizes[i]) {
				rawFormatCache_[profile_.rawSizes[i]] = {
					format.planes[0].bpl,
					format.planes[0].size,
				};
			}
		}
		if (rawFormatCache_.empty()) {
			rawVideo_.reset();
			rdiEntity_ = nullptr;
			rdiLink_ = nullptr;
		}
	}

	configuredPixSize_ = profile_.defaultOutputSize;
	configuredSensorSize_ = selectPixInputSize(profile_, sensorModel_, configuredPixSize_);
	configuredRawFormat_ = rawFormatForTransform(Transform::Identity);

	hasScalerCrop_ = pix_->controls().count(V4L2_CID_QCOM_CAMSS_IFE_CROP);
	hasBfRoi_ = pix_->controls().count(V4L2_CID_QCOM_CAMSS_BF_ROI);
	hasLsc_ = pix_->controls().count(V4L2_CID_QCOM_CAMSS_LSC);
	hasDemux_ = pix_->controls().count(V4L2_CID_QCOM_CAMSS_DEMUX);
	hasBpc_ = pix_->controls().count(V4L2_CID_QCOM_CAMSS_BPC);
	hasAbf_ = pix_->controls().count(V4L2_CID_QCOM_CAMSS_ABF);
	hasGtm_ = pix_->controls().count(V4L2_CID_QCOM_CAMSS_GTM);
	hasPdaf_ = pix_->controls().count(V4L2_CID_QCOM_CAMSS_PDAF);

	const CameraSensorProperties::SensorDelays &delays = sensor_->sensorDelays();
	if (delays.exposureDelay != 2 || delays.gainDelay != 2) {
		LOG(QcomPipeline, Error) << "CAMSS requires two-frame sensor control delays";
		return -EOPNOTSUPP;
	}

	ret = refreshSensorInfo();
	if (ret < 0)
		return ret;

	interpolateCcm(profile_, colourTemperature_, ccmQ7_);

	awb_ = std::vector<uint32_t>(QCOM_CAMSS_AWB_BG_REGIONS *
				     QCOM_CAMSS_AWB_BG_REGION_SIZE / sizeof(uint32_t));
	hist_ = std::vector<uint32_t>(QCOM_CAMSS_BHIST_BINS);
	bf_ = std::vector<uint64_t>(QCOM_CAMSS_BF_SIZE / sizeof(uint64_t));

	if (lens_) {
		int32_t position = 0;
		if (!lens_->getFocusPosition(&position)) {
			afPosition_ = std::clamp(position, afModel_->codeMin(),
						 afModel_->codeMax());
			afStep_ = afModel_->afCodeToStep(afPosition_);
			afOriginalPosition_ = afPosition_;
			afBestStep_ = afStep_;
		}
	}

	ControlInfoMap::Map ctrls;
	ctrls[&controls::AeEnable] = ControlInfo(false, true, true);
	ctrls[&controls::ExposureTimeMode] = ControlInfo(controls::ExposureTimeModeValues,
						       controls::ExposureTimeModeAuto);
	ctrls[&controls::AnalogueGainMode] = ControlInfo(controls::AnalogueGainModeValues,
						       controls::AnalogueGainModeAuto);
	ctrls[&controls::AeFlickerMode] = ControlInfo(
		{ { ControlValue(controls::AeFlickerModeOff), ControlValue(controls::AeFlickerModeManual),
		    ControlValue(controls::AeFlickerModeAuto) } },
		ControlValue(controls::AeFlickerModeOff));
	ctrls[&controls::AeFlickerPeriod] = ControlInfo(0, 1000000, 0);
	ctrls[&controls::FrameDurationLimits] = frameDurationInfo_;
	ctrls[&controls::draft::AeLock] = ControlInfo(false, true, false);
	ctrls[&controls::ExposureValue] = ControlInfo(kAeMinEv, kAeMaxEv, 0.0f);
	ctrls[&controls::ExposureTime] = ControlInfo(
		static_cast<int32_t>(exposureMin_ * lineDurationNs_ / 1000.0),
		static_cast<int32_t>((maxFrameLines_ - exposureMargin_) * lineDurationNs_ / 1000.0),
		static_cast<int32_t>(aeExposure_ * lineDurationNs_ / 1000.0));
	ctrls[&controls::AnalogueGain] = ControlInfo(
		static_cast<float>(gainMin_), static_cast<float>(gainMax_),
		static_cast<float>(aeGain_));
	/* All rear sensors share both parallel PM8150L flash channels. */
	auto usableFlash = [&](const char *name) -> MediaEntity * {
		MediaEntity *ent = media_->getEntityByName(name);
		if (ent && ent->function() == MEDIA_ENT_F_FLASH &&
		    access(ent->deviceNode().c_str(), R_OK | W_OK) == 0)
			return ent;
		return nullptr;
	};
	if (sensorModel_ != "imx520") {
		MediaEntity *whiteFlash = usableFlash("white:flash");
		MediaEntity *yellowFlash = usableFlash("yellow:flash");
		if (whiteFlash || yellowFlash)
			flash_ = std::make_unique<FlashDevice>(whiteFlash, yellowFlash);
	}
	smartFlash_ = smartFlashTuningForSensor(sensorEntity->name());
	if (flash_) {
		ctrls[&controls::draft::FlashMode] = ControlInfo(
			static_cast<int32_t>(controls::draft::FlashModeOff),
			static_cast<int32_t>(controls::draft::FlashModeTorch),
			static_cast<int32_t>(controls::draft::FlashModeOff));
		ctrls[&controls::draft::AePrecaptureTrigger] = ControlInfo(
			static_cast<int32_t>(controls::draft::AePrecaptureTriggerIdle),
			static_cast<int32_t>(controls::draft::AePrecaptureTriggerCancel),
			static_cast<int32_t>(controls::draft::AePrecaptureTriggerIdle));
		flashState_ = controls::draft::FlashStateReady;
	} else {
		flashState_ = controls::draft::FlashStateUnavailable;
	}
	hasOis_ = (sensor_->ois() != nullptr);
	if (hasOis_) {
		oisMode_ = controls::draft::OpticalImageStabilizationModeOn;
		ctrls[&controls::draft::OpticalImageStabilizationMode] = ControlInfo(
			static_cast<int32_t>(controls::draft::OpticalImageStabilizationModeOff),
			static_cast<int32_t>(controls::draft::OpticalImageStabilizationModeOn),
			static_cast<int32_t>(controls::draft::OpticalImageStabilizationModeOn));
	}
	ctrls[&controls::AwbEnable] = ControlInfo(false, true, true);
	ctrls[&controls::ColourGains] = ControlInfo(0.25f, 8.0f, 1.0f);
	if (qtiAwb_ || lgAwb_) {
		ctrls[&controls::AwbMode] = ControlInfo(
			{ { ControlValue(controls::AwbModeAuto),
			    ControlValue(controls::AwbModeIncandescent),
			    ControlValue(controls::AwbModeTungsten),
			    ControlValue(controls::AwbModeFluorescent),
			    ControlValue(controls::AwbModeIndoor),
			    ControlValue(controls::AwbModeDaylight),
			    ControlValue(controls::AwbModeCloudy) } },
			ControlValue(controls::AwbModeAuto));
		ctrls[&controls::ColourTemperature] = ControlInfo(1500, 12000, 5000);
	}
	if (qtiAwb_ || lgAwb_) {
		ctrls[&controls::draft::FaceDetectMode] = ControlInfo(
			{ { ControlValue(controls::draft::FaceDetectModeOff),
			    ControlValue(controls::draft::FaceDetectModeSimple),
			    ControlValue(controls::draft::FaceDetectModeFull) } },
			ControlValue(controls::draft::FaceDetectModeOff));
		ctrls[&controls::draft::FaceDetectFaceRectangles] = ControlInfo(
			Rectangle{},
			Rectangle(statsInputSize_.width, statsInputSize_.height,
				  statsInputSize_.width, statsInputSize_.height),
			Rectangle{});
		ctrls[&controls::draft::FaceDetectFaceScores] = ControlInfo(
			static_cast<uint8_t>(0), static_cast<uint8_t>(100), static_cast<uint8_t>(0));
	}
	properties_ = sensor_->properties();
	properties_.set(properties::ScalerCropMaximum, analogCrop_);
	if (hasScalerCrop_)
		ctrls[&controls::ScalerCrop] = ControlInfo(Rectangle(0, 0, 1, 1),
							  analogCrop_, analogCrop_);
	if (afEnabled_) {
		ctrls[&controls::AfMetering] = ControlInfo(
			controls::AfMeteringValues, ControlValue(controls::AfMeteringAuto));
		ctrls[&controls::AfWindows] = ControlInfo(Rectangle{}, analogCrop_, Rectangle{});
		ctrls[&controls::AfMode] = ControlInfo(
			{ { ControlValue(controls::AfModeManual),
			    ControlValue(controls::AfModeAuto),
			    ControlValue(controls::AfModeContinuous) } },
			ControlValue(controls::AfModeContinuous));
		ctrls[&controls::AfTrigger] = ControlInfo(controls::AfTriggerValues);
		ctrls[&controls::LensPosition] = ControlInfo(
			static_cast<float>(LgAfModel::kLensPositionMin),
			static_cast<float>(afModel_->lensPositionMax()),
			static_cast<float>(lensPosition()));
		ctrls[&controls::AfPause] = ControlInfo(
			{ { ControlValue(controls::AfPauseImmediate),
			    ControlValue(controls::AfPauseDeferred),
			    ControlValue(controls::AfPauseResume) } },
			ControlValue(controls::AfPauseResume));
	}

	if (!sensor_->testPatternModes().empty()) {
		std::vector<ControlValue> patterns;
		for (auto mode : sensor_->testPatternModes())
			patterns.emplace_back(mode);
		ctrls[&controls::draft::TestPatternMode] = ControlInfo(
			patterns, ControlValue(controls::draft::TestPatternModeOff));
	}

	controlInfo_ = ControlInfoMap(std::move(ctrls), controls::controls);
	closeAncillaryDevices();

	return 0;
}

int QcomCameraData::openAncillaryDevices(bool openFlash)
{
	int ret;
	flashOwned_ = false;
	if (openFlash && flash_) {
		ret = flash_->open();
		if (ret < 0)
			return ret;
		flashOwned_ = true;
	}
	if (lens_) {
		ret = lens_->open();
		if (ret < 0)
			return ret;
	}
	if (V4L2Subdevice *ois = sensor_->ois()) {
		ret = ois->open();
		if (ret < 0)
			return ret;
	}
	if (accelerometer_) {
		ret = accelerometer_->start();
		if (ret < 0) {
			LOG(QcomPipeline, Warning)
				<< "Failed to start SSC accelerometer, disabling gravity compensation";
			accelerometer_.reset();
		} else {
			refreshAfModel();
		}
	}
	return 0;
}

void QcomCameraData::closeAncillaryDevices()
{
	if (flashActive()) {
		flash_->turnOff();
		flash_->close();
	}
	flashOwned_ = false;
	if (accelerometer_)
		accelerometer_->stop();
	if (V4L2Subdevice *ois = sensor_->ois())
		ois->close();
	if (lens_)
		lens_->close();
}

int QcomCameraData::refreshSensorInfo(bool updateControls)
{
	IPACameraSensorInfo info;
	int ret = sensor_->sensorInfo(&info);
	if (ret)
		return ret;

	statsInputSize_ = info.outputSize;
	activeAreaSize_ = info.activeArea.size();
	analogCrop_ = info.analogCrop;
	if (updateControls)
		properties_.set(properties::ScalerCropMaximum, analogCrop_);
	updateAfWeights();
	lineDurationNs_ = 1e9 * info.minLineLength / info.pixelRate;
	frameDurationNs_ = std::llround(lineDurationNs_ * info.minFrameLength);
	sensorHeight_ = info.outputSize.height;
	minFrameLines_ = info.minFrameLength;
	maxFrameLines_ = info.maxFrameLength;
	const ControlInfoMap &controls = sensor_->controls();
	exposureMin_ = controls.at(V4L2_CID_EXPOSURE).min().get<int32_t>();
	exposureMargin_ = std::max<int32_t>(
		0, maxFrameLines_ - controls.at(V4L2_CID_EXPOSURE).max().get<int32_t>());
	const int64_t minDuration = frameDurationUs(minFrameLines_);
	const int64_t maxDuration = frameDurationUs(maxFrameLines_);
	const int64_t defaultDuration = std::clamp<int64_t>(16667, minDuration, maxDuration);
	const std::array<int64_t, 2> defaultDurations{ defaultDuration, defaultDuration };
	frameDurationInfo_ = ControlInfo(minDuration, maxDuration, std::span{ defaultDurations });
	setFrameDurationLimits(std::array<int64_t, 2>{ 0, 0 });
	gainMin_ = gainFromCode(profile_, controls.at(V4L2_CID_ANALOGUE_GAIN)
						 .min().get<int32_t>());
	gainMax_ = gainFromCode(profile_, controls.at(V4L2_CID_ANALOGUE_GAIN)
						 .max().get<int32_t>());

	const uint32_t ids[] = { V4L2_CID_EXPOSURE, V4L2_CID_ANALOGUE_GAIN };
	ControlList initial = sensor_->getControls(ids);
	if (initial.empty())
		return -EIO;
	aeExposure_ = initial.get(V4L2_CID_EXPOSURE).get<int32_t>();
	aeGain_ = gainFromCode(profile_,
			       initial.get(V4L2_CID_ANALOGUE_GAIN).get<int32_t>());

	if (updateControls && !controlInfo_.empty()) {
		ControlInfoMap::Map map;
		for (const auto &[id, range] : controlInfo_)
			map.emplace(id, range);
		map[&libcamera::controls::ExposureTime] = ControlInfo(
			static_cast<int32_t>(exposureMin_ * lineDurationNs_ / 1000),
			static_cast<int32_t>((maxFrameLines_ - exposureMargin_) * lineDurationNs_ / 1000),
			static_cast<int32_t>(aeExposure_ * lineDurationNs_ / 1000));
		map[&libcamera::controls::FrameDurationLimits] = frameDurationInfo_;
		if (afEnabled_)
			map[&libcamera::controls::AfWindows] = ControlInfo(Rectangle{}, analogCrop_, Rectangle{});
		controlInfo_ = ControlInfoMap(std::move(map), libcamera::controls::controls);
	}
	return 0;
}

int QcomCameraData::recordFrameState()
{
	FrameState state{ lens_ ? static_cast<float>(lensPosition()) : 0.0f,
			  afMode_, afState_, afPauseState_ };
	if (!frameStates_.empty() && frameStates_.rbegin()->second == state)
		return 0;

	uint32_t sequence;
	int ret = video_->ioctl(VIDIOC_QCOM_CAMSS_GET_FRAME_SEQUENCE, &sequence);
	if (ret)
		return ret;
	frameStates_[sequence] = state;
	while (frameStates_.size() > 64)
		frameStates_.erase(frameStates_.begin());
	LOG(QcomPipeline, Debug) << "Frame state " << sequence << " lens "
		<< std::setprecision(9) << state.lensPosition << " AF "
		<< state.afMode << " " << state.afState << " " << state.afPauseState;
	return 0;
}

int QcomCameraData::openCaptureDevices()
{
	int ret = pix_->open();
	if (ret < 0)
		return ret;

	ret = video_->open();
	if (ret < 0) {
		pix_->close();
		return ret;
	}

	if (rawVideo_) {
		ret = rawVideo_->open();
		if (ret < 0) {
			video_->close();
			pix_->close();
			return ret;
		}
	}
	return 0;
}

void QcomCameraData::closeCaptureDevices()
{
	cancelFlashStrobe(true);
	if (rawVideo_)
		rawVideo_->close();
	video_->close();
	pix_->close();
}

int QcomCameraData::setFormats(bool updateControls)
{
	int ret = setupLinks();
	if (ret < 0)
		return ret;

	const Size inputSize = configuredSensorSize_;
	inputSize_ = inputSize;
	V4L2SubdeviceFormat format;
	format.code = profile_.mediaBusCode;
	format.size = inputSize;

	ret = sensor_->setFormat(&format, transform_);
	if (ret < 0)
		return ret;

	const V4L2SubdeviceFormat sensorBusFormat = format;
	V4L2SubdeviceFormat pixOutputFormat = format;

	for (unsigned int i = 0; i < links_.size(); i++) {
		MediaLink *link = links_[i];
		MediaPad *sink = link->sink();

		if (sink->entity() == pixEntity_) {
			if (!pixConfigured_)
				continue;

			V4L2Subdevice subdev(sink->entity());
			ret = subdev.open();
			if (ret < 0)
				return ret;

			V4L2SubdeviceFormat sinkFormat = format;
			ret = subdev.setFormat(sink->index(), &sinkFormat);
			if (ret < 0)
				return ret;

			if (sinkFormat.code != format.code ||
			    sinkFormat.size != format.size) {
				LOG(QcomPipeline, Error)
					<< "Format mismatch at " << sink->entity()->name();
				return -EINVAL;
			}

			const Size &size = configuredPixSize_;
			Rectangle compose{ size.expandedToAspectRatio(format.size).alignedUpTo(2, 2) };
			ret = subdev.setSelection(sink->index(),
						  V4L2_SEL_TGT_COMPOSE,
						  &compose);
			if (ret < 0)
				return ret;

			if (compose.width < size.width || compose.height < size.height)
				return -EINVAL;

			Rectangle crop{ static_cast<int>((compose.width - size.width) / 2),
					static_cast<int>((compose.height - size.height) / 2),
					size };
			ret = subdev.setSelection(1, V4L2_SEL_TGT_CROP, &crop);
			if (ret < 0)
				return ret;

			scalerOutput_ = crop.size();
			defaultScaler_ = { static_cast<uint16_t>(compose.width),
					   static_cast<uint16_t>(compose.height),
					   static_cast<uint16_t>(crop.x),
					   static_cast<uint16_t>(crop.y) };
			activeScaler_ = defaultScaler_;

			V4L2SubdeviceFormat sourceFormat = format;
			sourceFormat.code = MEDIA_BUS_FMT_YUYV8_1_5X8;
			sourceFormat.size = size;
			ret = subdev.setFormat(1, &sourceFormat);
			if (ret < 0)
				return ret;
			pixOutputFormat = sourceFormat;
			continue;
		}

		if (sink->entity()->function() != MEDIA_ENT_F_IO_V4L) {
			V4L2Subdevice subdev(sink->entity());
			ret = subdev.open();
			if (ret < 0)
				return ret;

			V4L2SubdeviceFormat sinkFormat = format;
			ret = subdev.setFormat(sink->index(), &sinkFormat);
			if (ret < 0)
				return ret;

			if (sinkFormat.code != format.code ||
			    sinkFormat.size != format.size) {
				LOG(QcomPipeline, Error)
					<< "Format mismatch at " << sink->entity()->name();
				return -EINVAL;
			}
		}

		if (i + 1 < links_.size()) {
			MediaPad *source = links_[i + 1]->source();
			V4L2Subdevice subdev(source->entity());
			ret = subdev.open();
			if (ret < 0)
				return ret;

			V4L2SubdeviceFormat sourceFormat = format;
			ret = subdev.setFormat(source->index(), &sourceFormat);
			if (ret < 0)
				return ret;
			format = sourceFormat;
		}
	}

	if (pixConfigured_) {
		V4L2DeviceFormat videoFormat;
		videoFormat.fourcc = video_->toV4L2PixelFormat(formats::NV12);
		videoFormat.size = pixOutputFormat.size;
		videoFormat.colorSpace = configuredColorSpace_;

		ret = video_->setFormat(&videoFormat);
		if (ret < 0)
			return ret;

		if (videoFormat.fourcc != video_->toV4L2PixelFormat(formats::NV12) ||
		    videoFormat.size != pixOutputFormat.size)
			return -EINVAL;
	}

	if (rawConfigured_) {
		if (!rdiEntity_ || !rawVideo_)
			return -ENODEV;

		V4L2Subdevice rdiSubdev(rdiEntity_);
		ret = rdiSubdev.open();
		if (ret < 0)
			return ret;

		V4L2SubdeviceFormat rdiFormat = sensorBusFormat;
		ret = rdiSubdev.setFormat(0, &rdiFormat);
		if (ret < 0)
			return ret;
		if (rdiFormat.code != sensorBusFormat.code ||
		    rdiFormat.size != sensorBusFormat.size)
			return -EINVAL;

		ret = rdiSubdev.setFormat(1, &rdiFormat);
		if (ret < 0)
			return ret;

		V4L2DeviceFormat rawDeviceFormat;
		rawDeviceFormat.fourcc = rawVideo_->toV4L2PixelFormat(configuredRawFormat_);
		rawDeviceFormat.size = rdiFormat.size;
		rawDeviceFormat.colorSpace = ColorSpace::Raw;

		ret = rawVideo_->setFormat(&rawDeviceFormat);
		if (ret < 0)
			return ret;

		if (rawDeviceFormat.fourcc != rawVideo_->toV4L2PixelFormat(configuredRawFormat_) ||
		    rawDeviceFormat.size != rdiFormat.size)
			return -EINVAL;
	}

	ret = refreshSensorInfo(updateControls);
	if (!ret && pixConfigured_) {
		bfRoiProgrammed_ = false;
		programmedBfRoi_ = {};
		syncBfRoi();
	}
	if (!ret && pixConfigured_ && updateControls && hasScalerCrop_) {
		const Rectangle maxCrop = scalerCropRectangle();
		const Rectangle minCrop = minScalerCropRectangle();
		properties_.set(properties::ScalerCropMaximum, maxCrop);
		if (!controlInfo_.empty()) {
			ControlInfoMap::Map map;
			for (const auto &[id, range] : controlInfo_)
				map.emplace(id, range);
			map[&libcamera::controls::ScalerCrop] = ControlInfo(minCrop, maxCrop, maxCrop);
			controlInfo_ = ControlInfoMap(std::move(map), libcamera::controls::controls);
		}
	}
	return ret;
}


std::unique_ptr<CameraConfiguration>
QcomPipelineHandler::generateConfiguration(Camera *camera,
					   std::span<const StreamRole> roles)
{
	if (isTofCamera(camera))
		return tofCameraData(camera)->generateConfiguration(roles);

	QcomCameraData *data = cameraData(camera);
	auto config = std::make_unique<QcomCameraConfiguration>(data);

	if (roles.empty())
		return config;
	if (roles.size() > 2)
		return nullptr;

	bool hasPix = false;
	bool hasRaw = false;
	Size pixSize = data->profile_.defaultOutputSize;
	for (StreamRole role : roles) {
		if (role == StreamRole::Raw) {
			if (hasRaw || !data->rawVideo_)
				return nullptr;
			hasRaw = true;
		} else {
			if (hasPix)
				return nullptr;
			hasPix = true;
			if (role == StreamRole::StillCapture)
				pixSize = data->profile_.outputSizes[0];
		}
	}

	const PixelFormat rawFmt = data->rawFormatForTransform(Transform::Identity);
	for (StreamRole role : roles) {
		if (role == StreamRole::Raw) {
			std::map<PixelFormat, std::vector<SizeRange>> formats;
			std::vector<SizeRange> sizes;
			for (std::size_t i = 0; i < data->profile_.rawSizeCount; i++) {
				if (data->rawFormatCache_.count(data->profile_.rawSizes[i]))
					sizes.emplace_back(data->profile_.rawSizes[i],
							   data->profile_.rawSizes[i]);
			}
			formats[rawFmt] = std::move(sizes);

			StreamConfiguration cfg(formats);
			cfg.pixelFormat = rawFmt;
			cfg.size = hasPix
				? selectPixInputSize(data->profile_, data->sensorModel_, pixSize)
				: data->profile_.fullInputSize;
			cfg.colorSpace = ColorSpace::Raw;
			cfg.bufferCount = kBufferCount;
			config->addConfiguration(cfg);
		} else {
			std::map<PixelFormat, std::vector<SizeRange>> formats;
			std::vector<SizeRange> sizes;
			for (std::size_t i = 0; i < data->profile_.outputSizeCount; i++)
				sizes.emplace_back(data->profile_.outputSizes[i],
						   data->profile_.outputSizes[i]);
			formats[formats::NV12] = std::move(sizes);

			StreamConfiguration cfg(formats);
			cfg.pixelFormat = formats::NV12;
			cfg.size = pixSize;
			cfg.colorSpace = ColorSpace::Sycc;
			cfg.bufferCount = kBufferCount;
			config->addConfiguration(cfg);
		}
	}

	if (config->validate() == CameraConfiguration::Invalid)
		return nullptr;

	return config;
}

bool QcomPipelineHandler::hasCsiphyConflict(Camera *camera) const
{
	const QcomCameraData *target = static_cast<const QcomCameraData *>(camera->_d());
	if (!target->csiphyEntity_)
		return false;

	for (const VfeSlot &slot : vfeSlots_) {
		if (!slot.activeCamera || slot.activeCamera == camera)
			continue;
		const QcomCameraData *other =
			static_cast<const QcomCameraData *>(slot.activeCamera->_d());
		if (other->csiphyEntity_ == target->csiphyEntity_)
			return true;
	}
	return false;
}

int QcomPipelineHandler::allocateSlot(Camera *camera) const
{
	if (hasCsiphyConflict(camera))
		return -EBUSY;

	for (const VfeSlot &slot : vfeSlots_) {
		if (!slot.activeCamera || slot.activeCamera == camera)
			continue;
		const QcomCameraData *other =
			static_cast<const QcomCameraData *>(slot.activeCamera->_d());
		if (other->pixConfigured_ && other->configuredSensorSize_.width > 4096)
			return -EBUSY;
	}

	const QcomCameraData *data = static_cast<const QcomCameraData *>(camera->_d());
	for (std::size_t i = 0; i < vfeSlots_.size(); ++i) {
		if (vfeSlots_[i].activeCamera == camera)
			return static_cast<int>(i);
	}

	if (data->boundSlot_ >= 0 &&
	    static_cast<std::size_t>(data->boundSlot_) < vfeSlots_.size()) {
		const VfeSlot &bound = vfeSlots_[data->boundSlot_];
		if (!bound.activeCamera &&
		    (!bound.configuredCamera || bound.configuredCamera == camera))
			return data->boundSlot_;
	}

	for (std::size_t i = 0; i < vfeSlots_.size(); ++i) {
		if (!vfeSlots_[i].activeCamera && !vfeSlots_[i].configuredCamera)
			return static_cast<int>(i);
	}

	for (std::size_t i = 0; i < vfeSlots_.size(); ++i) {
		if (!vfeSlots_[i].activeCamera)
			return static_cast<int>(i);
	}

	return -EBUSY;
}

int QcomPipelineHandler::bindCameraSlot(Camera *camera, int slotIndex)
{
	if (slotIndex < 0 || static_cast<std::size_t>(slotIndex) >= vfeSlots_.size())
		return -EINVAL;

	QcomCameraData *data = cameraData(camera);
	const VfeSlot &slot = vfeSlots_[slotIndex];
	return data->bindVfeSlot(slotIndex, slot.pixEntity, slot.videoEntity,
				 slot.rdiEntity, slot.rawVideoEntity);
}

void QcomPipelineHandler::cleanupSession(Camera *camera, QcomCameraData *data)
{
	data->cancelFlashStrobe(true);
	if (data->flashActive()) {
		data->flash_->turnOff();
		data->flashMode_ = controls::draft::FlashModeOff;
		data->preflashState_ = QcomCameraData::PreflashState::Idle;
		data->flashState_ = controls::draft::FlashStateReady;
		data->precaptureTrigger_ = controls::draft::AePrecaptureTriggerIdle;
		data->ambientIndex_ = 0.0f;
		data->flashInfluence_ = 0.0f;
	}
	if (flashOwner_ == camera)
		flashOwner_ = nullptr;

	if (data->hasOis_ && data->sensor_->ois() && data->sensor_->ois()->isOpen())
		data->setOisMode(controls::draft::OpticalImageStabilizationModeOff);

	if (data->rawVideo_ && data->rawVideo_->isOpen()) {
		if (data->rawStarted_ || data->rawPendingStart_)
			data->rawVideo_->streamOff();
		data->rawVideo_->releaseBuffers();
	}
	data->rawStarted_ = false;
	data->rawPendingStart_ = false;

	if (data->video_ && data->video_->isOpen()) {
		if (data->videoStarted_)
			data->video_->streamOff();
		data->video_->releaseBuffers();
	}
	data->videoStarted_ = false;

	data->pdafActive_ = false;
	data->afUsedPdaf_ = false;
	data->afPdafConfirmed_ = false;
	data->afPdafDefocusStreak_ = 0;
	data->stopTofAssistIfActive();
	data->afUsedTof_ = false;
	data->afTofPendingStart_ = false;
	data->afTofScanStartNs_ = 0;
	data->afTofWaitDeadlineNs_ = 0;
	data->afTofFineExtensions_ = 0;
	data->afTofIdleCounter_ = 0;
	data->afTofDefocusStreak_ = 0;
	data->resetTestPattern();
	data->teardownLinks();
	data->closeCaptureDevices();
	data->fdEngine_.stop();
	data->hwFaces_.clear();
	data->externalFacesActive_ = false;
	data->fdFrameCounter_ = 0;
	data->frameContexts_.clear();
	data->lastStatsSequence_ = UINT32_MAX;
	data->lastStrobeSequence_ = UINT32_MAX;
	data->aeLocked_ = false;
	data->aeMotion_.reset();
	data->resetAwb();
	data->setFc4Engine(nullptr);
	for (VfeSlot &slot : vfeSlots_) {
		if (slot.activeCamera == camera)
			slot.activeCamera = nullptr;
	}
	data->closeAncillaryDevices();
}

int QcomPipelineHandler::configure(Camera *camera, CameraConfiguration *config)
{
	if (isTofCamera(camera))
		return tofCameraData(camera)->configure(config);

	QcomCameraConfiguration *qcomConfig = static_cast<QcomCameraConfiguration *>(config);
	if (qcomConfig->pixIndex_.has_value() && qcomConfig->sensorSize_.width > 4096) {
		for (const VfeSlot &entry : vfeSlots_) {
			if (entry.activeCamera && entry.activeCamera != camera)
				return -EBUSY;
		}
	}

	int slot = allocateSlot(camera);
	if (slot < 0)
		return slot;

	int ret = bindCameraSlot(camera, slot);
	if (ret < 0)
		return ret;

	QcomCameraData *data = cameraData(camera);
	ret = data->openCaptureDevices();
	if (ret < 0)
		return ret;
	auto closeDevices = utils::scope_exit{ [&]() { data->closeCaptureDevices(); } };

	const Transform previousTransform = data->transform_;
	const bool previousPix = data->pixConfigured_;
	const bool previousRaw = data->rawConfigured_;
	const Size previousPixSize = data->configuredPixSize_;
	const Size previousSensorSize = data->configuredSensorSize_;
	const PixelFormat previousRawFormat = data->configuredRawFormat_;
	const ColorSpace previousColorSpace = data->configuredColorSpace_;

	data->transform_ = qcomConfig->transform_;
	data->pixConfigured_ = qcomConfig->pixIndex_.has_value();
	data->rawConfigured_ = qcomConfig->rawIndex_.has_value();
	data->configuredSensorSize_ = qcomConfig->sensorSize_;
	if (qcomConfig->pixIndex_) {
		data->configuredPixSize_ = config->at(*qcomConfig->pixIndex_).size;
		data->configuredColorSpace_ =
			normalizePixColorSpace(config->at(*qcomConfig->pixIndex_).colorSpace);
	}
	if (qcomConfig->rawIndex_)
		data->configuredRawFormat_ = qcomConfig->rawFormat_;

	ret = data->setFormats(true);
	if (ret < 0) {
		data->transform_ = previousTransform;
		data->pixConfigured_ = previousPix;
		data->rawConfigured_ = previousRaw;
		data->configuredPixSize_ = previousPixSize;
		data->configuredSensorSize_ = previousSensorSize;
		data->configuredRawFormat_ = previousRawFormat;
		data->configuredColorSpace_ = previousColorSpace;
		return ret;
	}

	for (VfeSlot &entry : vfeSlots_) {
		if (entry.configuredCamera == camera)
			entry.configuredCamera = nullptr;
	}
	vfeSlots_[slot].configuredCamera = camera;

	if (qcomConfig->pixIndex_)
		config->at(*qcomConfig->pixIndex_).setStream(&data->stream_);
	if (qcomConfig->rawIndex_)
		config->at(*qcomConfig->rawIndex_).setStream(&data->rawStream_);

	return 0;
}

int QcomPipelineHandler::exportFrameBuffers(Camera *camera, Stream *stream,
					    std::vector<std::unique_ptr<FrameBuffer>> *buffers)
{
	if (isTofCamera(camera))
		return tofCameraData(camera)->exportFrameBuffers(stream, buffers);

	int slot = allocateSlot(camera);
	if (slot < 0)
		return slot;

	int ret = bindCameraSlot(camera, slot);
	if (ret < 0)
		return ret;

	QcomCameraData *data = cameraData(camera);
	const StreamConfiguration &cfg = stream->configuration();
	ret = data->openCaptureDevices();
	if (ret < 0)
		return ret;
	auto closeDevices = utils::scope_exit{ [&]() { data->closeCaptureDevices(); } };

	ret = data->setFormats(false);
	if (ret < 0)
		return ret;

	if (stream == &data->rawStream_) {
		if (!data->rawVideo_)
			return -ENODEV;
		return data->rawVideo_->exportBuffers(cfg.bufferCount, buffers);
	}
	return data->video_->exportBuffers(cfg.bufferCount, buffers);
}

int QcomPipelineHandler::start(Camera *camera, const ControlList *controls)
{
	if (isTofCamera(camera))
		return tofCameraData(camera)->start(controls);

	QcomCameraData *data = cameraData(camera);
	if (data->pixConfigured_ && data->configuredSensorSize_.width > 4096) {
		for (const VfeSlot &entry : vfeSlots_) {
			if (entry.activeCamera && entry.activeCamera != camera)
				return -EBUSY;
		}
	}

	int slot = allocateSlot(camera);
	if (slot < 0)
		return slot;

	int ret = bindCameraSlot(camera, slot);
	if (ret < 0)
		return ret;

	ret = data->openCaptureDevices();
	if (ret < 0)
		return ret;

	const bool claimFlash = data->flash_ && (!flashOwner_ || flashOwner_ == camera);
	auto errorCleanup = utils::scope_exit{ [&]() {
		cleanupSession(camera, data);
	} };

	ret = data->setFormats(false);
	if (ret < 0)
		return ret;

	if (data->pixConfigured_ && data->lgAwb_) {
		if (!fc4Engine_)
			fc4Engine_ = std::make_unique<FC4Engine>();
		data->setFc4Engine(fc4Engine_.get());
	}

	ret = data->openAncillaryDevices(claimFlash);
	if (ret < 0)
		return ret;
	if (data->flashActive()) {
		flashOwner_ = camera;
		data->flash_->turnOff();
		data->flashMode_ = controls::draft::FlashModeOff;
		data->preflashState_ = QcomCameraData::PreflashState::Idle;
		data->flashState_ = controls::draft::FlashStateReady;
		data->precaptureTrigger_ = controls::draft::AePrecaptureTriggerIdle;
		data->ambientIndex_ = 0.0f;
		data->flashInfluence_ = 0.0f;
	} else {
		data->flashMode_ = controls::draft::FlashModeOff;
		data->preflashState_ = QcomCameraData::PreflashState::Idle;
		data->flashState_ = controls::draft::FlashStateUnavailable;
		data->precaptureTrigger_ = controls::draft::AePrecaptureTriggerIdle;
	}

	if (data->hasOis_) {
		auto mode = controls
			? controls->get(controls::draft::OpticalImageStabilizationMode)
			: std::nullopt;
		ret = data->setOisMode(mode.value_or(controls::draft::OpticalImageStabilizationModeOn));
		if (ret)
			return ret;
	}

	data->lastStatsSequence_ = UINT32_MAX;
	data->lastStrobeSequence_ = UINT32_MAX;
	data->cancelFlashStrobe(true);
	data->statsTimestamp_ = 0;
	data->luxIndex_.reset();
	data->histogramTarget_.reset();
	data->aecLuma_.reset();
	data->aeTargetLuma_.reset();
	data->autoExposure_ = true;
	data->autoGain_ = true;
	data->aeEvStep_ = 0;
	data->flickerMode_ = controls::AeFlickerModeOff;
	data->flickerPeriod_ = 0;
	data->flickerDetected_ = 0;
	data->flickerDetector_.reset();
	data->aeLocked_ = false;
	data->lockedIndex_ = 0.0f;
	data->lockedEvStep_ = 0;
	data->aeSettled_ = false;
	data->awbEnabled_ = true;
	data->awbMode_ = controls::AwbModeAuto;
	data->faceDetectMode_ = controls::draft::FaceDetectModeOff;
	data->faceRect_.reset();
	data->lgFaces_.clear();
	data->hwFaces_.clear();
	data->externalFacesActive_ = false;
	data->fdFrameCounter_ = 0;
	data->fdEngine_.stop();
	data->afMode_ = controls::AfModeContinuous;
	data->afMetering_ = controls::AfMeteringAuto;
	data->afWindows_.clear();
	data->afPaused_ = false;
	data->afDeferredPause_ = false;
	data->afPauseState_ = controls::AfPauseStateRunning;
	data->afState_ = controls::AfStateIdle;
	data->afStage_ = QcomCameraData::AfStage::Idle;
	data->afUsedTof_ = false;
	data->afTofPendingStart_ = false;
	data->afTofScanStartNs_ = 0;
	data->afTofWaitDeadlineNs_ = 0;
	data->afTofFineExtensions_ = 0;
	data->afTofIdleCounter_ = 0;
	data->afTofDefocusStreak_ = 0;
	data->testPatternMode_ = controls::draft::TestPatternModeOff;
	data->bfRoiProgrammed_ = false;
	data->programmedBfRoi_ = {};
	data->abfProgrammed_ = false;
	data->gtmProgrammed_ = false;
	data->lscProgrammed_ = false;
	if (data->pixConfigured_)
		data->syncBfRoi();
	data->fc4StableCount_ = 0;
	data->fc4RefLuma_.reset();
	data->fc4RefBgRatio_.reset();
	data->latestFilteredOutdoorProb_ = 0.0f;
	data->aeMotion_.reset();
	data->frameStates_.clear();
	data->frameContexts_.clear();
	data->afSceneChange_.reset();
	data->videoStarted_ = false;
	data->rawStarted_ = false;
	data->rawPendingStart_ = false;
	if (data->afEnabled_) {
		ret = data->setLensPosition(data->afPosition_);
		if (ret)
			return ret;
	}

	if (controls) {
		ret = data->processControls(*controls);
		if (ret)
			return ret;
	}

	if (data->tofAssistEligible() && data->afMode_ != controls::AfModeManual)
		data->tofAssist_->ensureCalibrationAsync();

	if (data->pixConfigured_) {
		data->resetAwb();
		data->syncDemux();
		data->syncBpc();
		data->syncAbf(true);
		data->syncGtm(true);
		data->syncLsc(true);
		data->syncPdaf();
		ret = data->applyIfe(0);
		if (ret)
			return ret;

		if (data->afEnabled_ && data->afMode_ == controls::AfModeContinuous &&
		    !data->afPaused_)
			data->startAfScan(0);

		ret = data->recordFrameState();
		if (ret)
			return ret;

		ret = data->video_->importBuffers(data->stream_.configuration().bufferCount);
		if (ret < 0)
			return ret;
	}

	if (data->rawConfigured_) {
		ret = data->rawVideo_->importBuffers(data->rawStream_.configuration().bufferCount);
		if (ret < 0) {
			if (data->pixConfigured_)
				data->video_->releaseBuffers();
			return ret;
		}
	}

	for (VfeSlot &entry : vfeSlots_) {
		if (entry.configuredCamera == camera)
			entry.configuredCamera = nullptr;
	}
	vfeSlots_[slot].activeCamera = camera;
	vfeSlots_[slot].configuredCamera = camera;
	errorCleanup.release();

	return 0;
}

void QcomPipelineHandler::stopDevice(Camera *camera)
{
	if (isTofCamera(camera)) {
		tofCameraData(camera)->stopDevice();
		return;
	}

	cleanupSession(camera, cameraData(camera));
}

int QcomPipelineHandler::queueRequestDevice(Camera *camera, Request *request)
{
	if (isTofCamera(camera))
		return tofCameraData(camera)->queueRequest(request);

	QcomCameraData *data = cameraData(camera);
	FrameBuffer *pixBuffer = request->findBuffer(&data->stream_);
	FrameBuffer *rawBuffer = request->findBuffer(&data->rawStream_);

	if (!pixBuffer && !rawBuffer) {
		LOG(QcomPipeline, Error) << "Request has no VFE PIX or RDI buffer";
		return -ENOENT;
	}

	int ret = data->processControls(request->controls());
	if (ret)
		return ret;

	if (pixBuffer) {
		ret = data->queueFrameBuffer(pixBuffer);
		if (ret)
			return ret;
	}

	if (rawBuffer) {
		ret = data->queueRawBuffer(rawBuffer, pixBuffer != nullptr);
		if (ret) {
			if (pixBuffer) {
				/*
				 * pixBuffer is already queued in V4L2; keep the request
				 * alive until PIX completes instead of returning an error
				 * that would destroy the request prematurely.
				 */
				rawBuffer->_d()->metadata().status = FrameMetadata::FrameError;
				completeBuffer(request, rawBuffer);
				return 0;
			}
			return ret;
		}
	}

	return 0;
}

bool QcomPipelineHandler::match(DeviceEnumerator *enumerator)
{
	DeviceMatch dm("qcom-camss");
	dm.add("msm_vfe0_pix");

	media_ = acquireMediaDevice(enumerator, dm);
	if (!media_)
		return false;

	auto findOutputVideo = [](MediaEntity *entity) -> MediaEntity * {
		if (!entity)
			return nullptr;
		for (const MediaPad *pad : entity->pads()) {
			if (!(pad->flags() & MEDIA_PAD_FL_SOURCE))
				continue;
			for (MediaLink *link : pad->links()) {
				MediaEntity *next = link->sink()->entity();
				if (next->function() == MEDIA_ENT_F_IO_V4L)
					return next;
			}
		}
		return nullptr;
	};

	vfeSlots_.clear();
	for (unsigned int i = 0; i < 2; ++i) {
		MediaEntity *pix = media_->getEntityByName("msm_vfe" + std::to_string(i) + "_pix");
		MediaEntity *video = findOutputVideo(pix);
		if (!pix || !video)
			continue;
		MediaEntity *rdi = media_->getEntityByName("msm_vfe" + std::to_string(i) + "_rdi0");
		MediaEntity *rawVideo = findOutputVideo(rdi);
		vfeSlots_.push_back({ pix, video, rawVideo ? rdi : nullptr, rawVideo, nullptr, nullptr });
	}
	if (vfeSlots_.empty())
		return false;

	MediaEntity *tofRdi = media_->getEntityByName("msm_vfe3_rdi0");
	MediaEntity *tofVideo = findOutputVideo(tofRdi);
	std::vector<MediaEntity *> tofSensors;
	QcomCameraData *imx520Data = nullptr;
	TofCameraData *primaryTofData = nullptr;

	unsigned int registered = 0;
	for (MediaEntity *entity : media_->entities()) {
		if (entity->function() != MEDIA_ENT_F_CAM_SENSOR)
			continue;

		if (entity->name().find("irs2381c") != std::string::npos &&
		    tofRdi && tofVideo) {
			tofSensors.push_back(entity);
			continue;
		}

		const SensorProfile *profile = nullptr;
		for (const SensorProfile *candidate :
		     { &kImx363Profile, &kImx351Profile, &kImx520Profile,
		       &kS5k3m5Profile }) {
			if (entity->name().find(candidate->model) != std::string::npos) {
				profile = candidate;
				break;
			}
		}
		if (!profile)
			continue;

		auto data = std::make_unique<QcomCameraData>(this, media_, *profile);
		const VfeSlot &slot0 = vfeSlots_[0];
		int ret = data->init(entity, slot0.pixEntity, slot0.videoEntity,
				     slot0.rdiEntity, slot0.rawVideoEntity);
		if (ret < 0) {
			LOG(QcomPipeline, Error)
				<< "Failed to initialize " << entity->name() << ": " << ret;
			continue;
		}

		QcomCameraData *rawDataPtr = data.get();
		std::set<Stream *> streams{ &data->stream_ };
		if (data->rawVideo_)
			streams.insert(&data->rawStream_);
		std::shared_ptr<Camera> camera =
			Camera::create(std::move(data), entity->name(), streams);
		registerCamera(std::move(camera));
		if (profile == &kImx520Profile)
			imx520Data = rawDataPtr;
		registered++;
	}

	/* Register ToF depth cameras after RGB cameras to preserve default indices. */
	for (MediaEntity *entity : tofSensors) {
		auto tofData = std::make_unique<TofCameraData>(this, media_);
		int ret = tofData->init(entity, tofRdi, tofVideo);
		if (ret < 0) {
			LOG(QcomPipeline, Error)
				<< "Failed to initialize ToF sensor "
				<< entity->name() << ": " << ret;
			continue;
		}

		TofCameraData *rawTofPtr = tofData.get();
		std::set<Stream *> streams{
			&tofData->processedStream_,
			&tofData->rawStream_,
		};
		std::shared_ptr<Camera> camera =
			Camera::create(std::move(tofData), entity->name(), streams);
		tofCameras_.insert(camera.get());
		registerCamera(std::move(camera));
		if (!primaryTofData)
			primaryTofData = rawTofPtr;
		registered++;
	}

	if (imx520Data && primaryTofData) {
		imx520Data->setTofAssist(primaryTofData);
		LOG(QcomPipeline, Info)
			<< "Linked front ToF assist (irs2381c) to imx520";
	}

	if (!registered)
		LOG(QcomPipeline, Debug) << "No supported sensor found";

	return registered != 0;
}

REGISTER_PIPELINE_HANDLER(QcomPipelineHandler, "qcom")

} /* namespace libcamera */

