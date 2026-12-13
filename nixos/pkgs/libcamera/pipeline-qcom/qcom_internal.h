#pragma once
/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * Pipeline handler for the Qualcomm CAMSS IFE PIX path.
 *
 * The IFE performs debayering, white balance, colour correction, gamma and
 * NV12 conversion in hardware. AE, AWB and AF run on the IFE AWB/BHIST/BF
 * statistics exposed by the CAMSS video node.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <iterator>
#include <limits>
#include <map>
#include <iomanip>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include <linux/media-bus-format.h>
#include <linux/v4l2-controls.h>

#include <libcamera/base/file.h>
#include <libcamera/base/log.h>
#include <libcamera/base/utils.h>

#include <libcamera/camera.h>
#include <libcamera/color_space.h>
#include <libcamera/control_ids.h>
#include <libcamera/controls.h>
#include <libcamera/ipa/core_ipa_interface.h>
#include <libcamera/formats.h>
#include <libcamera/framebuffer.h>
#include <libcamera/geometry.h>
#include <libcamera/pixel_format.h>
#include <libcamera/property_ids.h>
#include <libcamera/stream.h>

#include "libcamera/internal/bayer_format.h"
#include "libcamera/internal/camera.h"
#include "libcamera/internal/camera_lens.h"
#include "libcamera/internal/camera_sensor.h"
#include "libcamera/internal/device_enumerator.h"
#include "libcamera/internal/dma_buf_allocator.h"
#include "libcamera/internal/formats.h"
#include "libcamera/internal/framebuffer.h"
#include "libcamera/internal/mapped_framebuffer.h"
#include "libcamera/internal/media_device.h"
#include "libcamera/internal/pipeline_handler.h"
#include "libcamera/internal/request.h"
#include "libcamera/internal/v4l2_subdevice.h"
#include "libcamera/internal/v4l2_videodevice.h"

#include "qcom_camss.h"
#include "lsc_calibration.h"
#include "pdaf_engine.h"
#include "fd_engine.h"
#include "fc4_engine.h"
#include "flicker_detector.h"
#include "lg_ae_motion.h"
#include "lg_awb_dnn_tuning.h"
#include "awb_front.h"
#include "imx520_awb_tuning.h"
#include "imx520_awb_calibration.h"
#include "lg_awb_tuning.h"
#include "lg_ae_flat_tuning.h"
#include "lg_awb_flat_input.h"
#include "lg_awb_calibration_tuning.h"
#include "lg_awb_manual.h"
#include "ae_convergence.h"
#include "ae_exposure_compensation.h"
#include "ae_histogram.h"
#include "ae_histogram_tuning.h"
#include "s5k3m5.h"
#include "ssc_accelerometer.h"
#include "imx351_tuning.h"
#include "imx363_tuning.h"
#include "imx520_tuning.h"
#include "tof_camera.h"

namespace libcamera {



LOG_DECLARE_CATEGORY(QcomPipeline)

inline constexpr uint32_t kLc898124ep1CidOisMode = V4L2_CID_USER_BASE + 0x10f0;
inline constexpr int32_t kLc898124ep1ModeMovie = 0;
inline constexpr int32_t kLc898124ep1ModeStill = 1;
inline constexpr int32_t kLc898124ep1ModeMoviePanTilt = 2;

class FlashDevice
{
public:
	explicit FlashDevice(MediaEntity *primary, MediaEntity *secondary = nullptr)
	{
		if (primary)
			devices_.push_back(std::make_unique<V4L2Subdevice>(primary));
		if (secondary)
			devices_.push_back(std::make_unique<V4L2Subdevice>(secondary));
	}

	int open()
	{
		if (devices_.empty())
			return -ENODEV;

		constexpr uint32_t required[] = {
			V4L2_CID_FLASH_LED_MODE,
			V4L2_CID_FLASH_INTENSITY,
			V4L2_CID_FLASH_TORCH_INTENSITY,
			V4L2_CID_FLASH_TIMEOUT,
			V4L2_CID_FLASH_STROBE,
		};

		for (auto &dev : devices_) {
			int ret = dev->open();
			if (ret < 0) {
				close();
				return ret;
			}

			const ControlInfoMap &info = dev->controls();
			for (uint32_t id : required) {
				if (!info.count(id)) {
					LOG(QcomPipeline, Error) << "Flash subdev missing control " << id;
					close();
					return -EOPNOTSUPP;
				}
			}
		}
		return 0;
	}

	void close()
	{
		for (auto &dev : devices_)
			dev->close();
		torchOn_ = false;
		strobeActive_ = false;
		strobeUntil_ = {};
	}

	void turnOff()
	{
		if (!isOpen())
			return;
		if (strobeActive_)
			stopStrobe();
		else if (setMode(V4L2_FLASH_LED_MODE_NONE))
			torchOn_ = false;
	}

	bool setTorch(bool on)
	{
		if (strobeActive_)
			stopStrobe();
		if (!setMode(on ? V4L2_FLASH_LED_MODE_TORCH : V4L2_FLASH_LED_MODE_NONE))
			return false;

		torchOn_ = on;
		strobeActive_ = false;
		strobeUntil_ = {};
		return true;
	}

	bool triggerFlash(int32_t requestedTimeoutUs = 200000)
	{
		if (!setMode(V4L2_FLASH_LED_MODE_FLASH))
			return false;
		torchOn_ = false;

		int32_t appliedTimeoutUs = requestedTimeoutUs;
		for (auto &dev : devices_) {
			const ControlInfoMap &info = dev->controls();
			const ControlInfo &timeoutInfo = info.at(V4L2_CID_FLASH_TIMEOUT);
			const int32_t timeoutUs = std::clamp<int32_t>(
				requestedTimeoutUs, timeoutInfo.min().get<int32_t>(),
				timeoutInfo.max().get<int32_t>());
			appliedTimeoutUs = std::min(appliedTimeoutUs, timeoutUs);

			ControlList controls(info);
			controls.set(V4L2_CID_FLASH_INTENSITY,
				     info.at(V4L2_CID_FLASH_INTENSITY).max());
			controls.set(V4L2_CID_FLASH_TIMEOUT, timeoutUs);
			if (!apply(*dev, controls))
				return false;
		}

		for (auto &dev : devices_) {
			ControlList strobe(dev->controls());
			strobe.set(V4L2_CID_FLASH_STROBE, 0);
			if (!apply(*dev, strobe))
				return false;
		}

		strobeActive_ = true;
		strobeUntil_ = std::chrono::steady_clock::now() +
			       std::chrono::microseconds(appliedTimeoutUs);
		return true;
	}

	void stopStrobe()
	{
		if (!isOpen()) {
			strobeActive_ = false;
			strobeUntil_ = {};
			torchOn_ = false;
			return;
		}

		if (strobeActive_) {
			for (auto &dev : devices_) {
				const ControlInfoMap &info = dev->controls();
				if (!info.count(V4L2_CID_FLASH_STROBE_STOP))
					continue;
				ControlList stop(info);
				stop.set(V4L2_CID_FLASH_STROBE_STOP, 0);
				int ret = dev->setControls(&stop);
				if (ret && ret != -EBUSY)
					LOG(QcomPipeline, Error) << "Failed to stop flash strobe: " << ret;
			}
		}

		setMode(V4L2_FLASH_LED_MODE_NONE);
		strobeActive_ = false;
		strobeUntil_ = {};
		torchOn_ = false;
	}

	bool isTorchOn() const { return torchOn_; }
	bool isStrobeActive() const
	{
		return strobeActive_ && std::chrono::steady_clock::now() < strobeUntil_;
	}

private:
	bool isOpen() const
	{
		return !devices_.empty() &&
		       std::all_of(devices_.begin(), devices_.end(),
				   [](const auto &dev) { return dev->isOpen(); });
	}

	bool setMode(int32_t mode)
	{
		bool ok = true;
		for (auto &dev : devices_) {
			const ControlInfoMap &info = dev->controls();
			ControlList controls(info);
			controls.set(V4L2_CID_FLASH_LED_MODE, mode);
			if (mode == V4L2_FLASH_LED_MODE_TORCH)
				controls.set(V4L2_CID_FLASH_TORCH_INTENSITY,
					     info.at(V4L2_CID_FLASH_TORCH_INTENSITY).max());
			if (!apply(*dev, controls))
				ok = false;
		}
		return ok;
	}

	bool apply(V4L2Subdevice &dev, ControlList &controls)
	{
		int ret = dev.setControls(&controls);
		if (ret)
			LOG(QcomPipeline, Error) << "Failed to set flash controls: " << ret;
		return ret == 0;
	}

	std::vector<std::unique_ptr<V4L2Subdevice>> devices_;
	bool torchOn_ = false;
	bool strobeActive_ = false;
	std::chrono::steady_clock::time_point strobeUntil_{};
};

struct SmartFlashTuning {
	bool smartEnabled;
	float strength;
	float floorPercentage;
	float saturationPreventionStrength;
	uint32_t minimumOffStatistics;
	uint32_t brightLevel;
	uint32_t brightLevelDifference;
	uint32_t minimumLuma;
	float minimumLumaAdjustment;
	float fluxRatio;
	bool flashTargetEnabled;
};

struct FlashEstimationResult {
	float lumaOff;
	float lumaLow;
	float lumaHigh;
	float flashInfluence;
	float lumaTarget;
	float targetIndex;
};


SmartFlashTuning smartFlashTuningForSensor(const std::string &model);
FlashEstimationResult estimateSmartFlash(
	const SmartFlashTuning &tuning,
	float aeLuxLogScale,
	float minimumIndex,
	float maximumIndex,
	float ambientIndex,
	float preflashIndex,
	const std::array<float, 256> &ambientZoneLuma,
	const std::array<float, 256> &preflashZoneLuma,
	const float (*meteringWeights)[16],
	float defaultTarget);

inline constexpr Size kNativeSize{ 2016, 1136 };
inline constexpr Size kFullSize{ 4032, 3024 };
inline constexpr Size kOutputSizes[] = {
	{ 4032, 3024 },
	{ 3840, 2160 },
	{ 2016, 1136 },
	{ 1920, 1080 },
	{ 1280, 720 },
	{ 1008, 568 },
	{ 1440, 1080 },
	{ 1280, 960 },
	{ 640, 480 },
	{ 640, 360 },
};
inline constexpr Size kImx520OutputSizes[] = {
	{ 3280, 2460 },
	{ 1632, 1224 },
	{ 1632, 924 },
	{ 1280, 720 },
	{ 1008, 568 },
	{ 1440, 1080 },
	{ 1280, 960 },
	{ 640, 480 },
	{ 640, 360 },
};
inline constexpr Size kImx351OutputSizes[] = {
	{ 4656, 3492 }, { 4032, 3024 }, { 3840, 2160 },
	{ 2320, 1312 }, { 2016, 1136 }, { 1920, 1080 },
	{ 1440, 1080 }, { 1280, 960 }, { 1280, 720 },
	{ 1008, 568 }, { 640, 480 }, { 640, 360 },
};
inline constexpr Size kImx363RawSizes[] = {
	{ 4032, 3024 },
	{ 4032, 2272 },
	{ 2016, 1512 },
	{ 2016, 1136 },
};
inline constexpr Size kS5k3m5RawSizes[] = {
	{ 4032, 3024 },
	{ 4032, 2272 },
	{ 2016, 1512 },
	{ 2016, 1136 },
	{ 1008, 568 },
};
inline constexpr Size kImx351RawSizes[] = {
	{ 4656, 3492 },
	{ 3840, 2160 },
	{ 2328, 1744 },
	{ 2328, 1312 },
};
inline constexpr Size kImx520RawSizes[] = {
	{ 3280, 2460 },
	{ 3280, 1848 },
	{ 1640, 1232 },
	{ 1640, 924 },
};
inline constexpr unsigned int kBufferCount = 4;

inline constexpr uint64_t kAfSettleNs = 50ULL * 1000 * 1000;
inline constexpr uint64_t kAfSettleFrames = 2;
inline constexpr uint64_t kTofCalWaitNs = 120ULL * 1000 * 1000;
inline constexpr uint64_t kTofAssistTimeoutNs = 350ULL * 1000 * 1000;

using namespace qcom;

enum class GainModel {
	Linear32,
	SonyInverse512,
	SonyInverse1024,
};


struct SensorProfile {
	const char *model;
	uint32_t mediaBusCode;
	Size fullInputSize;
	Size nativeInputSize;
	bool fullResolutionOutput;
	const Size *outputSizes;
	std::size_t outputSizeCount;
	Size defaultOutputSize;
	const Size *rawSizes;
	std::size_t rawSizeCount;
	double fNumber;
	GainModel gainModel;
	const CcmEntry *ccmEntries;
	std::size_t ccmEntryCount;
	QtiAwbFrontConfiguration (*awbConfiguration)() = nullptr;
	LgAwbPipelineConfiguration (*lgAwbConfiguration)() = nullptr;
	LgAeFlatConfiguration (*lgAwbFlatConfiguration)() = nullptr;
	std::array<unsigned int, 2> (*lgAwbEepromOffsets)() = nullptr;
	const LscEepromSpec *lscEepromSpecs = nullptr;
	std::size_t lscEepromSpecCount = 0;
	uint32_t pdafEepromOffset = 0;
	const PdafModeSpec *pdafModes = nullptr;
	std::size_t pdafModeCount = 0;
	const AeLuxZone *aeLuxZones;
	std::size_t aeLuxZoneCount;
	const AeExposureKnee *aeExposureKnees;
	std::size_t aeExposureKneeCount;
	const float (*aeMetering)[16];
	double aeAggressiveness;
	double aeLuxFilterFactor;
	double aeLuxReferenceLuma8;
	double aeLuxLumaMinimum8;
	double aeLuxLogScale;
	double aeToleranceSteps;
	double aeUnitStep;
	const double *aeRgbWeights;
	const AeHistogramTuning *aeHistogram;
};


extern const SensorProfile kS5k3m5Profile;
extern const SensorProfile kImx363Profile;
extern const SensorProfile kImx351Profile;
extern const SensorProfile kImx520Profile;

ColorSpace normalizePixColorSpace(const std::optional<ColorSpace> &requested);
double gainFromCode(const SensorProfile &profile, int32_t code);
int32_t gainToCode(const SensorProfile &profile, double gain);
std::optional<double> aeRegionLuma(const SensorProfile &profile,
				   const uint64_t sums[4],
				   const uint64_t counts[4]);
double profileTotalExposure(const AeExposureKnee &knee);
double aeExposureIndex(const SensorProfile &profile, double total);
double aeExposureForIndex(const SensorProfile &profile, double index);
double aeLuxIndex(const SensorProfile &profile, double exposureIndex,
		  double luma10);
double aeTargetForLux(const SensorProfile &profile, double lux);
void aeAllocateExposure(const SensorProfile &profile, double total,
			double &gain, double &exposureNs);
void interpolateCcm(const SensorProfile &profile, double cct,
		    int16_t (&matrix)[9]);
std::optional<int32_t> awbModePresetCct(int32_t mode);
bool isSupportedAwbMode(int32_t mode);
uint64_t monotonicNs();
int64_t boottimeOffsetNs();
Size selectPixInputSize(const SensorProfile &profile, const std::string &sensorModel,
			const Size &requested);
Size closestSize(std::span<const Size> sizes, const Size &requested);
bool isRawPixelFormat(PixelFormat format);

template<std::size_t Size>
int readFile(const std::filesystem::path &path, off_t offset,
	     std::array<uint8_t, Size> *data)
{
	File file(path.string());
	if (!file.open(File::OpenModeFlag::ReadOnly))
		return file.error();
	if (file.seek(offset) != offset)
		return -EIO;

	ssize_t bytes = file.read(*data);
	if (bytes < 0)
		return bytes;
	return bytes == static_cast<ssize_t>(data->size()) ? 0 : -EIO;
}
uint32_t readBe32(const std::array<uint8_t, 4> &data);
int calibrationSource(const std::string &sensorId, unsigned int *cameraId,
		      std::filesystem::path *nvmem);
int loadAfModel(unsigned int cameraId, const std::filesystem::path &nvmem,
		std::optional<LgAfModel> *model);

class QcomCameraData : public Camera::Private
{
public:
	QcomCameraData(PipelineHandler *pipe, std::shared_ptr<MediaDevice> media,
		       const SensorProfile &profile)
		: Camera::Private(pipe), media_(std::move(media)), profile_(profile)
	{
	}

	int init(MediaEntity *sensorEntity, MediaEntity *pixEntity,
		 MediaEntity *videoEntity, MediaEntity *rdiEntity,
		 MediaEntity *rawVideoEntity);
	int bindVfeSlot(int slotIndex, MediaEntity *pixEntity,
			MediaEntity *videoEntity, MediaEntity *rdiEntity,
			MediaEntity *rawVideoEntity);
	int teardownLinks();
	int openAncillaryDevices(bool openFlash);
	void closeAncillaryDevices();
	void setFc4Engine(FC4Engine *engine) { fc4Engine_ = engine; }
	PixelFormat rawFormatForTransform(Transform transform) const;
	int setFormats(bool updateControls = true);
	int openCaptureDevices();
	void closeCaptureDevices();
	int refreshSensorInfo(bool updateControls = true);
	void setScalerCrop(const Rectangle &crop);
	Rectangle scalerCropRectangle() const;
	Rectangle minScalerCropRectangle() const;
	void syncBfRoi();
	void syncDemux();
	void syncBpc();
	void syncAbf(bool force = false);
	void syncGtm(bool force = false);
	void syncPdaf();
	const PdafModeSpec *activePdafMode() const;
	PdafResult measurePdaf();
	void setTofAssist(TofCameraData *tof) { tofAssist_ = tof; }
	bool tofAssistEligible() const
	{
		return afEnabled_ && tofAssist_ &&
		       testPatternMode_ == controls::draft::TestPatternModeOff;
	}
	void stopTofAssistIfActive();
	TofDepthRoiSample measureTofDepth(uint64_t minTimestampNs) const;
	void syncLsc(bool force = false);
	float estimateLux() const;
	int32_t activeFlickerPeriod() const;
	void applyAwbTemperature(int32_t cct);
	void resetAwb();
	void resetAwbProcessing();
	int recordFrameState();
	int applyIfe(uint32_t sequence);
	qcom_camss_ife_config ifeConfiguration() const;
	int transferIfe(qcom_camss_ife_config &config, const V4L2Request *request, bool read);
	int queueFrameBuffer(FrameBuffer *buffer);
	int queueRawBuffer(FrameBuffer *buffer, bool pixQueued);
	int completeIfe(FrameBuffer *buffer, uint32_t sequence);
	void onFrameStart(uint32_t sequence);
	void cancelFlashStrobe(bool turnOffHardware);
	void imageBufferReady(FrameBuffer *buffer);
	void rawBufferReady(FrameBuffer *buffer);
	int processControls(const ControlList &controls);
	void resetTestPattern();
	int setOisMode(int32_t mode);
	int setLensPosition(int position);
	int startAfMove(int step);
	void startAfScan(uint64_t timestamp);
	void updateAfWeights();
	double lensPosition() const;
	int lensPositionToCode(double position) const;

	struct FormatGeometry {
		unsigned int stride;
		unsigned int frameSize;
	};
	std::map<Size, FormatGeometry> formatCache_;
	std::map<Size, FormatGeometry> rawFormatCache_;
	Stream stream_;
	Stream rawStream_;
	std::unique_ptr<CameraSensor> sensor_;
	std::unique_ptr<V4L2Subdevice> pix_;
	Transform transform_ = Transform::Identity;
	std::unique_ptr<V4L2VideoDevice> video_;
	std::unique_ptr<V4L2VideoDevice> rawVideo_;

	std::shared_ptr<MediaDevice> media_;
	const SensorProfile &profile_;
	MediaEntity *sensorEntity_ = nullptr;
	MediaEntity *csiphyEntity_ = nullptr;
	int boundSlot_ = -1;
	std::vector<MediaEntity *> path_;
	std::vector<MediaLink *> links_;
	MediaEntity *pixEntity_ = nullptr;
	MediaEntity *rdiEntity_ = nullptr;
	MediaLink *rdiLink_ = nullptr;
	bool pixConfigured_ = true;
	bool rawConfigured_ = false;
	Size configuredPixSize_;
	Size configuredSensorSize_;
	PixelFormat configuredRawFormat_;
	ColorSpace configuredColorSpace_ = ColorSpace::Sycc;

	/* Statistics buffers. */
	std::vector<uint32_t> awb_;
	std::vector<uint32_t> hist_;
	std::vector<uint64_t> bf_;
	uint32_t lastStatsSequence_ = UINT32_MAX;
	uint64_t statsTimestamp_ = 0;

	/* Sensor timing and control ranges. */
	double lineDurationNs_ = 1.0;
	uint64_t frameDurationNs_ = 0;
	int32_t sensorHeight_ = 0;
	int32_t minFrameLines_ = 0;
	int32_t maxFrameLines_ = 0;
	int32_t exposureMargin_ = 0;
	std::array<int32_t, 2> frameLengthLimits_{};
	ControlInfo frameDurationInfo_;
	uint64_t lensSetTimestamp_ = 0;
	bool videoStarted_ = false;
	bool rawStarted_ = false;
	bool rawPendingStart_ = false;
	FrameBuffer *failedBuffer_ = nullptr;
	FrameBuffer *failedRawBuffer_ = nullptr;
	struct IfeState {
		double red = 1.0;
		double blue = 1.0;
		double green = 1.0;
		double cct = 4250.0;
		bool awbEnabled = true;
		bool awbLocked = false;
		int32_t awbMode = controls::AwbModeAuto;
		std::array<float, 9> ccm = {
			214.0f / 128, -93.0f / 128, 7.0f / 128,
			-38.0f / 128, 170.0f / 128, -5.0f / 128,
			6.0f / 128, -157.0f / 128, 279.0f / 128,
		};
	};
	struct FrameState {
		float lensPosition;
		int afMode;
		int afState;
		int afPauseState;

		bool operator==(const FrameState &) const = default;
	};
	struct FrameContext {
		std::unique_ptr<V4L2Request> request;
		IfeState ife;
		ControlList sensor;
		bool autoExposure;
		bool autoGain;
		bool aeLocked;
		float exposureValue;
		int32_t aeState;
		int32_t flickerMode;
		int32_t flickerPeriod;
		int32_t flickerDetected;
		std::array<int64_t, 2> frameDurationLimits;
		int64_t frameDuration = 0;
		Rectangle scalerCrop;
		int32_t flashMode;
		int32_t flashState;
		int32_t precaptureTrigger;
		int32_t oisMode;
		int32_t afMetering;
		std::vector<Rectangle> afWindows;
		int32_t testPatternMode;
	};
	std::map<FrameBuffer *, FrameContext> frameContexts_;
	std::map<uint32_t, FrameState> frameStates_;
	int32_t exposureMin_ = 1;
	int32_t exposureMax_ = 1;
	double gainMin_ = 1.0;
	double gainMax_ = 1.0;

	/* AE state. */
	int32_t flickerMode_ = controls::AeFlickerModeOff;
	int32_t flickerPeriod_ = 0;
	int32_t flickerDetected_ = 0;
	FlickerDetector flickerDetector_;
	bool autoExposure_ = true;
	bool autoGain_ = true;
	bool aeLocked_ = false;
	float lockedIndex_ = 0.0f;
	int lockedEvStep_ = 0;
	bool aeSettled_ = false;
	int aeEvStep_ = 0;
	double aeExposure_ = 1000.0;
	double aeGain_ = 1.0;
	std::optional<double> luxIndex_;
	AeHistogramTarget histogramTarget_;
	std::optional<double> aecLuma_;
	std::optional<double> aeTargetLuma_;

	/* Flash & precapture state. */
	enum class PreflashState {
		Idle,
		EnterSkip,
		Settling,
		Settled,
	};
	std::unique_ptr<FlashDevice> flash_;
	bool flashOwned_ = false;
	bool flashActive() const { return flash_ && flashOwned_; }
	struct PendingFlashStrobe {
		bool armed = false;
		bool active = false;
		uint32_t fireSof = 0;
		uint32_t stopSof = 0;
		int32_t timeoutUs = 200000;
		FrameBuffer *targetBuffer = nullptr;
	};
	PendingFlashStrobe flashStrobe_{};
	uint32_t lastStrobeSequence_ = UINT32_MAX;
	PreflashState preflashState_ = PreflashState::Idle;
	int preflashSkipFrames_ = 0;
	int preflashSettledFrames_ = 0;
	int preflashFrameCounter_ = 0;
	float preflashIndex_ = 0.0f;
	float mainFlashIndex_ = 0.0f;
	float ambientIndex_ = 0.0f;
	float flashInfluence_ = 0.0f;
	int32_t flashMode_ = controls::draft::FlashModeOff;
	int32_t flashState_ = controls::draft::FlashStateReady;
	int32_t precaptureTrigger_ = controls::draft::AePrecaptureTriggerIdle;
	SmartFlashTuning smartFlash_{};
	mutable std::array<float, 256> currentZoneLuma_{};
	std::array<float, 256> ambientZoneLuma_{};
	std::array<float, 256> preflashZoneLuma_{};

	/* OIS state. */
	bool hasOis_ = false;
	int32_t oisMode_ = controls::draft::OpticalImageStabilizationModeOn;

	/* AWB state. */
	bool awbEnabled_ = true;
	bool awbLocked_ = false;
	int32_t awbMode_ = controls::AwbModeAuto;
	double awbGainR_ = 1.0;
	double awbGainB_ = 1.0;
	double awbGainG_ = 1.0;
	std::unique_ptr<QtiAwbFront> qtiAwb_;
	std::optional<QtiAwbFaceRectangle> faceRect_;
	int32_t faceDetectMode_ = controls::draft::FaceDetectModeOff;
	uint8_t reportedFaceScore_ = 0;
	std::vector<LgAwbFaceInput> lgFaces_;
	qcom::HardwareFdEngine fdEngine_;
	std::vector<qcom::HardwareFace> hwFaces_;
	bool externalFacesActive_ = false;
	uint32_t fdFrameCounter_ = 0;
	std::unique_ptr<LgAwbPipeline> lgAwb_;
	std::unique_ptr<LgAwbFlatInput> lgFlat_;
	FC4Engine *fc4Engine_ = nullptr;
	uint64_t fc4Generation_ = 1;
	uint32_t fc4StableCount_ = 0;
	std::optional<float> fc4RefLuma_;
	std::optional<std::array<float, 2>> fc4RefBgRatio_;
	std::optional<std::array<float, 4>> latestIqm_;
	uint32_t lastIqmSequence_ = 0;
	Size inputSize_{};
	static constexpr int kMotionFrequency = 2; /* 60Hz anti-flicker matching baseline AE profile knees */
	float latestFilteredOutdoorProb_ = 0.0f;
	LgAeMotion aeMotion_;
	std::string sensorModel_;
	LgAwbWhiteBalanceCalibration awbCalibration_{};
	LgAwbBgStatistics lgBg_;
	unsigned int awbCameraId_ = 0, awbMinimumGrayCount_ = 0;
	float awbFlatMetric_ = 0;
	LgAwbRgb awbInitialGains_{};
	int32_t awbInitialCct_ = 0;
	int32_t awbFrame_ = 0;
	Size statsInputSize_;
	Size activeAreaSize_;
	Rectangle analogCrop_;
	LscCalibration lscCalibration_;
	double grGbRatio_ = 1.0;
	bool hasScalerCrop_ = false;
	bool hasBfRoi_ = false;
	bool hasLsc_ = false;
	bool hasDemux_ = false;
	bool hasBpc_ = false;
	bool hasAbf_ = false;
	bool hasGtm_ = false;
	bool hasPdaf_ = false;
	bool pdafActive_ = false;
	std::optional<PdafCalibration> pdafCalibration_;
	std::vector<uint8_t> pdafBuf_;
	bool abfProgrammed_ = false;
	bool abfProgrammedEnabled_ = false;
	double abfProgrammedGain_ = 0.0;
	bool gtmProgrammed_ = false;
	bool gtmProgrammedEnabled_ = false;
	bool lscProgrammed_ = false;
	bool lscProgrammedEnabled_ = false;
	double lscProgrammedCct_ = 0.0;
	Rectangle lscProgrammedCrop_{};
	Transform lscProgrammedTransform_ = Transform::Identity;
	bool bfRoiProgrammed_ = false;
	qcom_camss_bf_roi activeBfRoi_ = {};
	qcom_camss_bf_roi programmedBfRoi_ = {};
	Size scalerOutput_;
	qcom_camss_ife_crop defaultScaler_ = {};
	qcom_camss_ife_crop activeScaler_ = {};
	double colourTemperature_ = 4250.0;
	int16_t ccmQ7_[9] = { 214, -93, 7, -38, 170, -5, 6, -157, 279 };

	/* AF state. */
	enum class AfStage {
		Idle,
		Warmup,
		Pdaf,
		Tof,
		Coarse,
		Fine,
		Confirm,
		Restore,
	};

	bool afEnabled_ = false;
	bool afUsedPdaf_ = false;
	bool afPdafConfirmed_ = false;
	unsigned int afPdafAttempts_ = 0;
	unsigned int afPdafIdleCounter_ = 0;
	unsigned int afPdafDefocusStreak_ = 0;
	TofCameraData *tofAssist_ = nullptr;
	bool afUsedTof_ = false;
	bool afTofPendingStart_ = false;
	uint64_t afTofScanStartNs_ = 0;
	uint64_t afTofWaitDeadlineNs_ = 0;
	int afFineStartStep_ = 0;
	unsigned int afTofFineExtensions_ = 0;
	unsigned int afTofIdleCounter_ = 0;
	unsigned int afTofDefocusStreak_ = 0;
	int32_t afMetering_ = controls::AfMeteringAuto;
	std::vector<Rectangle> afWindows_;
	std::array<double, QCOM_CAMSS_BF_ROIS> afWeights_{};
	int32_t testPatternMode_ = controls::draft::TestPatternModeOff;
	int afMode_ = controls::AfModeContinuous;
	int afPauseState_ = controls::AfPauseStateRunning;
	bool afPaused_ = false;
	bool afDeferredPause_ = false;
	bool afLowLight_ = false;
	AfStage afStage_ = AfStage::Idle;
	int afState_ = controls::AfStateIdle;
	int afPosition_ = 0;
	int afStep_ = 0;
	int afOriginalPosition_ = 0;
	int afBestStep_ = 0;
	int afFineEndStep_ = 0;
	double afBestScore_ = -1.0;
	unsigned int afFineSamples_ = 0;
	LgAfSearchStats afSearch_;
	LgAfSceneChange afSceneChange_;
	uint64_t afNextEval_ = 0;

private:
	int findPath(MediaEntity *sensor, MediaEntity *target);
	int setupLinks();
	void setIfeWb(double gainR, double gainG, double gainB);
	void setManualAwb(double gainR, double gainB, std::optional<int32_t> cct);
	void fetchStats();
	struct AeLimits {
		double minExposure;
		double maxExposure;
		double minGain;
		double maxGain;
	};
	bool aeEnabled() const { return autoExposure_ || autoGain_; }
	AeLimits aeLimits() const;
	std::pair<double, double> allocateExposure(double energy, const AeLimits &limits) const;
	bool updateAe(uint32_t sequence, double luma, float appliedIndex, double appliedGain);
	std::optional<double> meteringLuma(bool applyWeights) const;
	std::optional<double> measuredLuma() const;
	void updateAwb(bool aeSettled);
	void updateAf(uint64_t timestamp, bool aeSettled);
	void completeAfScan(bool success);
	void refreshAfModel();
	bool trackAfGravity();
	double focusScore() const;
	std::pair<double, double> quantizedExposureForFlicker(double exposure, double gain) const;
	void setFrameDurationLimits(std::span<const int64_t, 2> limits);
	int64_t frameDurationUs(int32_t lines) const;
	void updateMetadata(Request *request, uint32_t sequence);
	uint64_t lensReadyTimestamp() const;

	CameraLens *lens_ = nullptr;
	std::unique_ptr<SscAccelerometer> accelerometer_;
	std::optional<LgAfModel> afModel_;
};

class QcomCameraConfiguration : public CameraConfiguration
{
public:
	explicit QcomCameraConfiguration(QcomCameraData *data)
		: data_(data)
	{
	}

	Status validate() override;

	Transform transform_ = Transform::Identity;
	std::optional<unsigned int> pixIndex_;
	std::optional<unsigned int> rawIndex_;
	Size sensorSize_;
	PixelFormat rawFormat_;

private:
	QcomCameraData *data_;
};

class QcomPipelineHandler : public PipelineHandler
{
public:
	QcomPipelineHandler(CameraManager *manager)
		: PipelineHandler(manager)
	{
	}

	std::unique_ptr<CameraConfiguration>
	generateConfiguration(Camera *camera, std::span<const StreamRole> roles) override;
	int configure(Camera *camera, CameraConfiguration *config) override;
	int exportFrameBuffers(Camera *camera, Stream *stream,
			       std::vector<std::unique_ptr<FrameBuffer>> *buffers) override;
	int start(Camera *camera, const ControlList *controls) override;
	void stopDevice(Camera *camera) override;
	int queueRequestDevice(Camera *camera, Request *request) override;
	bool match(DeviceEnumerator *enumerator) override;

private:
	struct VfeSlot {
		MediaEntity *pixEntity = nullptr;
		MediaEntity *videoEntity = nullptr;
		MediaEntity *rdiEntity = nullptr;
		MediaEntity *rawVideoEntity = nullptr;
		Camera *activeCamera = nullptr;
		Camera *configuredCamera = nullptr;
	};

	QcomCameraData *cameraData(Camera *camera)
	{
		return static_cast<QcomCameraData *>(camera->_d());
	}

	bool isTofCamera(const Camera *camera) const
	{
		return tofCameras_.count(camera) != 0;
	}

	TofCameraData *tofCameraData(Camera *camera)
	{
		return static_cast<TofCameraData *>(camera->_d());
	}

	bool hasCsiphyConflict(Camera *camera) const;
	int allocateSlot(Camera *camera) const;
	int bindCameraSlot(Camera *camera, int slotIndex);
	void cleanupSession(Camera *camera, QcomCameraData *data);

	std::shared_ptr<MediaDevice> media_;
	std::vector<VfeSlot> vfeSlots_;
	std::set<const Camera *> tofCameras_;
	Camera *flashOwner_ = nullptr;
	std::unique_ptr<FC4Engine> fc4Engine_;
};

} /* namespace libcamera */
