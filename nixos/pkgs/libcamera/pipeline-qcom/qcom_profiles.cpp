/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include "qcom_internal.h"

namespace libcamera {

SmartFlashTuning smartFlashTuningForSensor(const std::string &model)
{
	if (model.find("imx363") != std::string::npos) {
		return {
			.smartEnabled = false,
			.strength = 1.3f,
			.floorPercentage = 0.9f,
			.saturationPreventionStrength = 0.6f,
			.minimumOffStatistics = 3,
			.brightLevel = 200,
			.brightLevelDifference = 30,
			.minimumLuma = 15,
			.minimumLumaAdjustment = 1.0f,
			.fluxRatio = 9.0f,
			.flashTargetEnabled = true,
		};
	}
	if (model.find("imx351") != std::string::npos || model.find("s5k3m5") != std::string::npos) {
		return {
			.smartEnabled = true,
			.strength = 1.5f,
			.floorPercentage = 0.9f,
			.saturationPreventionStrength = 0.7f,
			.minimumOffStatistics = 3,
			.brightLevel = 190,
			.brightLevelDifference = 30,
			.minimumLuma = 15,
			.minimumLumaAdjustment = 0.55f,
			.fluxRatio = 9.0f,
			.flashTargetEnabled = false,
		};
	}
	return {
		.smartEnabled = false,
		.strength = 1.0f,
		.floorPercentage = 1.0f,
		.saturationPreventionStrength = 0.0f,
		.minimumOffStatistics = 0,
		.brightLevel = 255,
		.brightLevelDifference = 0,
		.minimumLuma = 0,
		.minimumLumaAdjustment = 0.0f,
		.fluxRatio = 1.0f,
		.flashTargetEnabled = false,
	};
}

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
	float defaultTarget)
{
	float deltaIndex = ambientIndex - preflashIndex;
	float exposureRatio = std::pow(10.0f, deltaIndex / aeLuxLogScale);

	double weightSum = 0.0;
	double lumaOffSum = 0.0;
	double lumaLowSum = 0.0;

	for (std::size_t i = 0; i < 256; ++i) {
		float lumaOff = ambientZoneLuma[i];
		float lumaLowNorm = preflashZoneLuma[i] * exposureRatio;
		float deltaLuma = lumaLowNorm - lumaOff;

		float smartWeight = 1.0f;
		if (tuning.smartEnabled) {
			if (deltaLuma > 1.0f) {
				smartWeight = tuning.strength;
				if (lumaLowNorm > static_cast<float>(tuning.brightLevel))
					smartWeight *= (1.0f - tuning.saturationPreventionStrength);
			} else {
				smartWeight = tuning.floorPercentage;
			}
		}

		float baseWeight = meteringWeights ? meteringWeights[i / 16][i % 16] : 1.0f;
		float w = baseWeight * smartWeight;
		weightSum += w;
		lumaOffSum += w * lumaOff;
		lumaLowSum += w * lumaLowNorm;
	}

	float lumaOff = weightSum > 0.0 ? static_cast<float>(lumaOffSum / weightSum) : 0.0f;
	float lumaLow = weightSum > 0.0 ? static_cast<float>(lumaLowSum / weightSum) : 0.0f;
	float lumaBounce = std::max(0.0f, lumaLow - lumaOff);

	float lumaHigh = lumaOff + tuning.fluxRatio * lumaBounce;
	float flashInfluence = lumaHigh > 0.0f ? (tuning.fluxRatio * lumaBounce) / lumaHigh : 0.0f;

	float lumaTarget = defaultTarget;
	if (tuning.flashTargetEnabled) {
		float flashTarget = 22.0f;
		if (ambientIndex >= 450.0f)
			flashTarget = 14.0f;
		else if (ambientIndex >= 362.0f)
			flashTarget = 14.0f;
		else if (ambientIndex >= 290.0f)
			flashTarget = 18.0f;
		else if (ambientIndex >= 166.0f)
			flashTarget = 20.0f;
		lumaTarget = defaultTarget * (1.0f - flashInfluence) + flashTarget * flashInfluence;
	}

	float ratio = lumaHigh / std::max(1.0f, lumaTarget);
	float deltaTargetIndex = aeLuxLogScale * std::log10(std::max(0.01f, ratio));
	float targetIndex = std::clamp(ambientIndex - deltaTargetIndex, minimumIndex, maximumIndex);

	return {
		lumaOff,
		lumaLow,
		lumaHigh,
		flashInfluence,
		lumaTarget,
		targetIndex
	};
}


constexpr LscEepromSpec kImx363LscSpecs[] = {
	{ 0x06fc, 3000.0 },
	{ 0x0386, 4000.0 },
	{ 0x0010, 5100.0 },
};
constexpr LscEepromSpec kS5k3m5LscSpecs[] = {
	{ 0x06fc, 3000.0 },
	{ 0x0386, 4000.0 },
	{ 0x0010, 5100.0 },
};
constexpr LscEepromSpec kImx351LscSpecs[] = {
	{ 0x0a00, 3000.0 },
	{ 0x038a, 4000.0 },
	{ 0x000c, 5100.0 },
};
constexpr LscEepromSpec kImx520LscSpecs[] = {
	{ 0x0010, 5100.0 },
};

/*
 * VFE WM1 in MODE_MIPI_RAW writes 128-bit AXI beats, so every line stride is
 * 16-byte aligned (5040 B for 4032 px, 2528 B for 2016 px, 640 B for 504 px).
 */
constexpr PdafModeSpec kImx363PdafModes[] = {
	{ { 4032, 3024 }, 1, 0x2b, 4032, 756, 5040, 1.0, PdafLayout::DualPdColLR, 0.0, 1.0 },
	{ { 4032, 2272 }, 1, 0x2b, 4032, 568, 5040, 1.0, PdafLayout::DualPdColLR, 0.1243, 0.7513 },
	{ { 2016, 1512 }, 1, 0x2b, 2016, 378, 2528, 2.0, PdafLayout::DualPdColLR, 0.0, 1.0 },
	{ { 2016, 1136 }, 1, 0x2b, 2016, 284, 2528, 2.0, PdafLayout::DualPdColLR, 0.1243, 0.7513 },
};

constexpr PdafModeSpec kS5k3m5PdafModes[] = {
	{ { 4032, 3024 }, 1, 0x30, 504, 752, 640, 1.0, PdafLayout::SparseS5k3m5Row8, 0.0, 1.0 },
	{ { 4032, 2272 }, 1, 0x30, 504, 560, 640, 1.0, PdafLayout::SparseS5k3m5Row8, 0.1243, 0.7513 },
	{ { 2016, 1512 }, 1, 0x30, 504, 752, 640, 1.0, PdafLayout::SparseS5k3m5Row8, 0.0, 1.0 },
	{ { 2016, 1136 }, 1, 0x30, 504, 560, 640, 1.0, PdafLayout::SparseS5k3m5Row8, 0.1243, 0.7513 },
};

ColorSpace normalizePixColorSpace(const std::optional<ColorSpace> &requested)
{
	if (!requested)
		return ColorSpace::Sycc;

	static const ColorSpace kRec709Full{
		ColorSpace::Primaries::Rec709,
		ColorSpace::TransferFunction::Rec709,
		ColorSpace::YcbcrEncoding::Rec709,
		ColorSpace::Range::Full,
	};
	if (*requested == ColorSpace::Sycc ||
	    *requested == ColorSpace::Rec709 ||
	    *requested == ColorSpace::Smpte170m ||
	    *requested == kRec709Full)
		return *requested;

	return ColorSpace::Sycc;
}


const SensorProfile kS5k3m5Profile = {
	.model = "s5k3m5",
	.mediaBusCode = MEDIA_BUS_FMT_SGBRG10_1X10,
	.fullInputSize = kFullSize,
	.nativeInputSize = kNativeSize,
	.fullResolutionOutput = true,
	.outputSizes = kOutputSizes,
	.outputSizeCount = std::size(kOutputSizes),
	.defaultOutputSize = kNativeSize,
	.rawSizes = kS5k3m5RawSizes,
	.rawSizeCount = std::size(kS5k3m5RawSizes),
	.fNumber = 2.4,
	.gainModel = GainModel::Linear32,
	.ccmEntries = kCcmEntries,
	.ccmEntryCount = std::size(kCcmEntries),
	.lgAwbConfiguration = s5k3m5LgAwbPipelineConfiguration,
	.lgAwbFlatConfiguration = s5k3m5LgAeFlatConfiguration,
	.lgAwbEepromOffsets = s5k3m5LgAwbEepromOffsets,
	.lscEepromSpecs = kS5k3m5LscSpecs,
	.lscEepromSpecCount = std::size(kS5k3m5LscSpecs),
	.pdafEepromOffset = 0x0b10,
	.pdafModes = kS5k3m5PdafModes,
	.pdafModeCount = std::size(kS5k3m5PdafModes),
	.aeLuxZones = kAeLuxZones,
	.aeLuxZoneCount = std::size(kAeLuxZones),
	.aeExposureKnees = kAeExposureKnees,
	.aeExposureKneeCount = std::size(kAeExposureKnees),
	.aeMetering = kAeMetering,
	.aeAggressiveness = kAeAggressiveness,
	.aeLuxFilterFactor = kAeLuxFilterFactor,
	.aeLuxReferenceLuma8 = kAeLuxReferenceLuma8,
	.aeLuxLumaMinimum8 = kAeLuxLumaMinimum8,
	.aeLuxLogScale = kAeLuxLogScale,
	.aeToleranceSteps = kAeToleranceSteps,
	.aeUnitStep = kAeUnitStep,
	.aeRgbWeights = kAeRgbWeights,
	.aeHistogram = &kS5k3m5HistogramTuning,
};

const SensorProfile kImx363Profile = {
	.model = "imx363",
	.mediaBusCode = MEDIA_BUS_FMT_SBGGR10_1X10,
	.fullInputSize = kFullSize,
	.nativeInputSize = kNativeSize,
	.fullResolutionOutput = true,
	.outputSizes = kOutputSizes,
	.outputSizeCount = std::size(kOutputSizes),
	.defaultOutputSize = kNativeSize,
	.rawSizes = kImx363RawSizes,
	.rawSizeCount = std::size(kImx363RawSizes),
	.fNumber = 1.5,
	.gainModel = GainModel::SonyInverse512,
	.ccmEntries = kImx363CcmEntries,
	.ccmEntryCount = std::size(kImx363CcmEntries),
	.lgAwbConfiguration = imx363LgAwbPipelineConfiguration,
	.lgAwbFlatConfiguration = imx363LgAeFlatConfiguration,
	.lgAwbEepromOffsets = imx363LgAwbEepromOffsets,
	.lscEepromSpecs = kImx363LscSpecs,
	.lscEepromSpecCount = std::size(kImx363LscSpecs),
	.pdafEepromOffset = 0x0a99,
	.pdafModes = kImx363PdafModes,
	.pdafModeCount = std::size(kImx363PdafModes),
	.aeLuxZones = kImx363AeLuxZones,
	.aeLuxZoneCount = std::size(kImx363AeLuxZones),
	.aeExposureKnees = kImx363AeExposureKnees,
	.aeExposureKneeCount = std::size(kImx363AeExposureKnees),
	.aeMetering = kAeMetering,
	.aeAggressiveness = kImx363AeAggressiveness,
	.aeLuxFilterFactor = kImx363AeLuxFilterFactor,
	.aeLuxReferenceLuma8 = kImx363AeLuxReferenceLuma8,
	.aeLuxLumaMinimum8 = kImx363AeLuxLumaMinimum8,
	.aeLuxLogScale = kImx363AeLuxLogScale,
	.aeToleranceSteps = kImx363AeToleranceSteps,
	.aeUnitStep = kImx363AeUnitStep,
	.aeRgbWeights = kAeRgbWeights,
	.aeHistogram = &kImx363HistogramTuning,
};

const SensorProfile kImx351Profile = {
	.model = "imx351",
	.mediaBusCode = MEDIA_BUS_FMT_SBGGR10_1X10,
	.fullInputSize = { 4656, 3492 },
	.nativeInputSize = { 2328, 1312 },
	.fullResolutionOutput = true,
	.outputSizes = kImx351OutputSizes,
	.outputSizeCount = std::size(kImx351OutputSizes),
	.defaultOutputSize = kNativeSize,
	.rawSizes = kImx351RawSizes,
	.rawSizeCount = std::size(kImx351RawSizes),
	.fNumber = 1.9,
	.gainModel = GainModel::SonyInverse1024,
	.ccmEntries = kImx351CcmEntries,
	.ccmEntryCount = std::size(kImx351CcmEntries),
	.lgAwbConfiguration = imx351LgAwbPipelineConfiguration,
	.lgAwbFlatConfiguration = imx351LgAeFlatConfiguration,
	.lgAwbEepromOffsets = imx351LgAwbEepromOffsets,
	.lscEepromSpecs = kImx351LscSpecs,
	.lscEepromSpecCount = std::size(kImx351LscSpecs),
	.aeLuxZones = kImx351AeLuxZones,
	.aeLuxZoneCount = std::size(kImx351AeLuxZones),
	.aeExposureKnees = kImx351AeExposureKnees,
	.aeExposureKneeCount = std::size(kImx351AeExposureKnees),
	.aeMetering = kImx351AeMetering,
	.aeAggressiveness = kImx351AeAggressiveness,
	.aeLuxFilterFactor = kImx351AeLuxFilterFactor,
	.aeLuxReferenceLuma8 = kImx351AeLuxReferenceLuma8,
	.aeLuxLumaMinimum8 = kImx351AeLuxLumaMinimum8,
	.aeLuxLogScale = kImx351AeLuxLogScale,
	.aeToleranceSteps = kImx351AeToleranceSteps,
	.aeUnitStep = kImx351AeUnitStep,
	.aeRgbWeights = kAeRgbWeights,
	.aeHistogram = &kImx351HistogramTuning,
};

const SensorProfile kImx520Profile = {
	.model = "imx520",
	.mediaBusCode = MEDIA_BUS_FMT_SGBRG10_1X10,
	.fullInputSize = { 3280, 2460 },
	.nativeInputSize = { 1640, 924 },
	.fullResolutionOutput = true,
	.outputSizes = kImx520OutputSizes,
	.outputSizeCount = std::size(kImx520OutputSizes),
	.defaultOutputSize = { 1632, 924 },
	.rawSizes = kImx520RawSizes,
	.rawSizeCount = std::size(kImx520RawSizes),
	.fNumber = 1.7,
	.gainModel = GainModel::SonyInverse1024,
	.ccmEntries = kImx520CcmEntries,
	.ccmEntryCount = std::size(kImx520CcmEntries),
	.awbConfiguration = imx520AwbConfiguration,
	.lscEepromSpecs = kImx520LscSpecs,
	.lscEepromSpecCount = std::size(kImx520LscSpecs),
	.aeLuxZones = kImx520AeLuxZones,
	.aeLuxZoneCount = std::size(kImx520AeLuxZones),
	.aeExposureKnees = kImx520AeExposureKnees,
	.aeExposureKneeCount = std::size(kImx520AeExposureKnees),
	.aeMetering = kAeMetering,
	.aeAggressiveness = kImx520AeAggressiveness,
	.aeLuxFilterFactor = kImx520AeLuxFilterFactor,
	.aeLuxReferenceLuma8 = kImx520AeLuxReferenceLuma8,
	.aeLuxLumaMinimum8 = kImx520AeLuxLumaMinimum8,
	.aeLuxLogScale = kImx520AeLuxLogScale,
	.aeToleranceSteps = kImx520AeToleranceSteps,
	.aeUnitStep = kImx520AeUnitStep,
	.aeRgbWeights = kAeRgbWeights,
	.aeHistogram = &kImx520HistogramTuning,
};


double gainFromCode(const SensorProfile &profile, int32_t code)
{
	if (profile.gainModel == GainModel::Linear32)
		return code / 32.0;
	if (profile.gainModel == GainModel::SonyInverse512)
		return 512.0 / (512.0 - code);

	return 1024.0 / (1024.0 - code);
}

int32_t gainToCode(const SensorProfile &profile, double gain)
{
	if (profile.gainModel == GainModel::Linear32)
		return static_cast<int32_t>(gain * 32.0);
	if (profile.gainModel == GainModel::SonyInverse512)
		return static_cast<int32_t>(512.0 - 512.0 / gain);

	return std::lround(1024.0 - 1024.0 / gain);
}

std::optional<double> aeRegionLuma(const SensorProfile &profile,
				   const uint64_t sums[4],
				   const uint64_t counts[4])
{
	double values[4];
	for (unsigned int c = 0; c < 4; c++) {
		if (!counts[c])
			return std::nullopt;
		/* BG statistics already include hardware black-level correction. */
		values[c] = static_cast<double>(sums[c]) / counts[c];
	}

	return profile.aeRgbWeights[0] * values[0] +
	       profile.aeRgbWeights[1] * (values[2] + values[3]) * 0.5 +
	       profile.aeRgbWeights[2] * values[1];
}

double profileTotalExposure(const AeExposureKnee &knee)
{
	return knee.gain * knee.exposureNs;
}

double aeExposureIndex(const SensorProfile &profile, double total)
{
	const AeExposureKnee *knees = profile.aeExposureKnees;
	if (total <= profileTotalExposure(knees[0]))
		return knees[0].index;

	for (std::size_t i = 0; i + 1 < profile.aeExposureKneeCount; i++) {
		double lower = profileTotalExposure(knees[i]);
		double upper = profileTotalExposure(knees[i + 1]);
		if (total <= upper) {
			double t = (std::log2(total) - std::log2(lower)) /
				   (std::log2(upper) - std::log2(lower));
			return knees[i].index + t *
			       (knees[i + 1].index - knees[i].index);
		}
	}

	return knees[profile.aeExposureKneeCount - 1].index;
}

double aeExposureForIndex(const SensorProfile &profile, double index)
{
	const AeExposureKnee *knees = profile.aeExposureKnees;
	if (index <= knees[0].index)
		return profileTotalExposure(knees[0]);
	for (std::size_t i = 0; i + 1 < profile.aeExposureKneeCount; i++) {
		if (index <= knees[i + 1].index) {
			double t = (index - knees[i].index) /
				   (knees[i + 1].index - knees[i].index);
			return profileTotalExposure(knees[i]) *
			       std::pow(profileTotalExposure(knees[i + 1]) /
					profileTotalExposure(knees[i]), t);
		}
	}
	return profileTotalExposure(knees[profile.aeExposureKneeCount - 1]);
}

double aeLuxIndex(const SensorProfile &profile, double exposureIndex,
		  double luma10)
{
	double luma8 = std::max(luma10 / kAeTargetScale,
				profile.aeLuxLumaMinimum8);
	return std::max(0.0, exposureIndex + profile.aeLuxLogScale *
				     std::log10(profile.aeLuxReferenceLuma8 / luma8));
}

double aeTargetForLux(const SensorProfile &profile, double lux)
{
	const AeLuxZone *zones = profile.aeLuxZones;
	if (lux <= zones[0].start)
		return zones[0].target8;

	for (std::size_t i = 0; i + 1 < profile.aeLuxZoneCount; i++) {
		const AeLuxZone &zone = zones[i];
		const AeLuxZone &next = zones[i + 1];
		if (lux <= zone.end)
			return zone.target8;
		if (lux < next.start) {
			double t = (lux - zone.end) / (next.start - zone.end);
			return zone.target8 + t * (next.target8 - zone.target8);
		}
	}

	return zones[profile.aeLuxZoneCount - 1].target8;
}

void aeAllocateExposure(const SensorProfile &profile, double total,
			double &gain, double &exposureNs)
{
	const AeExposureKnee *knees = profile.aeExposureKnees;
	if (total <= profileTotalExposure(knees[0])) {
		gain = knees[0].gain;
		exposureNs = knees[0].exposureNs;
		return;
	}

	for (std::size_t i = 0; i + 1 < profile.aeExposureKneeCount; i++) {
		double lower = profileTotalExposure(knees[i]);
		double upper = profileTotalExposure(knees[i + 1]);
		if (total <= upper) {
			double t = (std::log2(total) - std::log2(lower)) /
				   (std::log2(upper) - std::log2(lower));
			gain = knees[i].gain *
			       std::pow(knees[i + 1].gain / knees[i].gain, t);
			exposureNs = total / gain;
			return;
		}
	}

	const AeExposureKnee &last = knees[profile.aeExposureKneeCount - 1];
	gain = last.gain;
	exposureNs = last.exposureNs;
}

void interpolateCcm(const SensorProfile &profile, double cct,
		    int16_t (&coefficients)[9])
{
	const CcmEntry *entries = profile.ccmEntries;
	cct = std::clamp(cct, static_cast<double>(entries[0].cct),
			 static_cast<double>(entries[profile.ccmEntryCount - 1].cct));
	std::size_t i = 0;
	while (i + 2 < profile.ccmEntryCount && cct > entries[i + 1].cct)
		i++;
	const CcmEntry &lower = entries[i];
	const CcmEntry &upper = entries[i + 1];
	double t = (cct - lower.cct) / (upper.cct - lower.cct);
	for (unsigned int j = 0; j < 9; j++)
		coefficients[j] = std::lround(lower.q7[j] +
					       t * (upper.q7[j] - lower.q7[j]));
}

std::optional<int32_t> awbModePresetCct(int32_t mode)
{
	switch (mode) {
	case controls::AwbModeIncandescent:
		return 2850;
	case controls::AwbModeTungsten:
		return 3200;
	case controls::AwbModeFluorescent:
		return 4000;
	case controls::AwbModeIndoor:
		return 3500;
	case controls::AwbModeDaylight:
		return 5500;
	case controls::AwbModeCloudy:
		return 7000;
	default:
		return std::nullopt;
	}
}

bool isSupportedAwbMode(int32_t mode)
{
	return mode == controls::AwbModeAuto || awbModePresetCct(mode).has_value();
}

uint64_t monotonicNs()
{
	return std::chrono::duration_cast<std::chrono::nanoseconds>(
		utils::clock::now().time_since_epoch()).count();
}

int64_t boottimeOffsetNs()
{
	uint64_t bestSpan = UINT64_MAX;
	int64_t offset = 0;
	for (unsigned int attempt = 0; attempt < 5; ++attempt) {
		struct timespec bootTime;
		uint64_t before = monotonicNs();
		if (clock_gettime(CLOCK_BOOTTIME, &bootTime))
			return -errno;
		uint64_t after = monotonicNs();
		uint64_t span = after >= before ? after - before : UINT64_MAX;
		if (span < bestSpan) {
			bestSpan = span;
			int64_t bootNs = static_cast<int64_t>(bootTime.tv_sec) * 1000000000LL +
					 bootTime.tv_nsec;
			int64_t mid = static_cast<int64_t>(before + span / 2);
			offset = std::max<int64_t>(0, bootNs - mid);
			if (bestSpan < 20000)
				break;
		}
	}
	return offset;
}

Size selectPixInputSize(const SensorProfile &profile, const std::string &sensorModel,
			const Size &pixSize)
{
	if (profile.fullResolutionOutput && pixSize == profile.outputSizes[0])
		return profile.fullInputSize;
	if (pixSize == Size{ 3840, 2160 }) {
		if (sensorModel == "imx351")
			return { 3840, 2160 };
		if (sensorModel == "imx363" || sensorModel == "s5k3m5")
			return { 4032, 2272 };
	}
	/* M09 (2016x1512) supports 120 fps with VC=1 PDAF; VFE center-crops 1920x1440 to 1080p. */
	if (sensorModel == "imx363" && pixSize == Size{ 1920, 1080 })
		return { 2016, 1512 };
	if (pixSize.width * 3 == pixSize.height * 4) {
		if (sensorModel == "imx520")
			return { 1640, 1232 };
		if (sensorModel == "imx363" || sensorModel == "s5k3m5")
			return { 2016, 1512 };
		if (sensorModel == "imx351" && pixSize.width <= 2328)
			return { 2328, 1744 };
		if (profile.fullResolutionOutput)
			return profile.fullInputSize;
	}
	if (sensorModel == "s5k3m5" && pixSize.width <= 1008 && pixSize.height <= 568)
		return { 1008, 568 };
	return profile.nativeInputSize;
}

Size closestSize(std::span<const Size> sizes, const Size &requested)
{
	auto distance = [&requested](const Size &candidate) {
		double dx = static_cast<double>(candidate.width) / requested.width - 1.0;
		double dy = static_cast<double>(candidate.height) / requested.height - 1.0;
		return dx * dx + dy * dy;
	};
	return *std::min_element(sizes.begin(), sizes.end(),
				 [&distance](const Size &a, const Size &b) {
					 return distance(a) < distance(b);
				 });
}

bool isRawPixelFormat(PixelFormat format)
{
	const PixelFormatInfo &info = PixelFormatInfo::info(format);
	return info.isValid() && info.colourEncoding == PixelFormatInfo::ColourEncodingRAW;
}

uint32_t readBe32(const std::array<uint8_t, 4> &data)
{
	return static_cast<uint32_t>(data[0]) << 24 |
	       static_cast<uint32_t>(data[1]) << 16 |
	       static_cast<uint32_t>(data[2]) << 8 |
	       data[3];
}

int calibrationSource(const std::string &sensorId, unsigned int *cameraId,
		      std::filesystem::path *nvmem)
{
	const std::filesystem::path sensorNode =
		std::filesystem::path("/sys/firmware/devicetree") /
		sensorId.substr(sensorId.starts_with('/') ? 1 : 0);
	std::array<uint8_t, 4> property;

	int ret = readFile(sensorNode / "lg,camera-id", 0, &property);
	if (ret) {
		LOG(QcomPipeline, Error)
			<< "Failed to read LG camera ID from " << sensorNode;
		return ret;
	}
	*cameraId = readBe32(property);

	ret = readFile(sensorNode / "nvmem", 0, &property);
	if (ret) {
		LOG(QcomPipeline, Error)
			<< "Failed to read NVMEM provider from " << sensorNode;
		return ret;
	}
	uint32_t providerPhandle = readBe32(property);

	std::error_code errorCode;
	std::filesystem::path provider;
	for (const auto &entry : std::filesystem::directory_iterator(
		     "/sys/bus/nvmem/devices", errorCode)) {
		std::array<uint8_t, 4> phandle;
		if (!readFile(entry.path() / "of_node/phandle", 0, &phandle) &&
		    readBe32(phandle) == providerPhandle) {
			provider = entry.path();
			break;
		}
	}
	if (errorCode) {
		LOG(QcomPipeline, Error)
			<< "Failed to enumerate NVMEM devices: " << errorCode.message();
		return -errorCode.value();
	}
	if (provider.empty()) {
		LOG(QcomPipeline, Error)
			<< "NVMEM provider " << providerPhandle << " not found";
		return -ENODEV;
	}

	*nvmem = provider / "nvmem";
	return 0;
}

int loadAfModel(unsigned int cameraId, const std::filesystem::path &nvmem,
		std::optional<LgAfModel> *model)
{
	std::array<uint8_t, LgAfModel::kEepromBlockSize> block;
	int ret = readFile(nvmem, LgAfModel::eepromOffset(cameraId), &block);
	if (ret) {
		LOG(QcomPipeline, Error) << "Failed to read AF calibration from " << nvmem;
		return ret;
	}
	std::string reason;
	*model = LgAfModel::fromEeprom(cameraId, block, &reason);
	if (!*model) {
		LOG(QcomPipeline, Error) << "Invalid AF calibration: " << reason;
		return -EINVAL;
	}
	return 0;
}


} /* namespace libcamera */
