/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

#include "awb_front_configuration.h"
#include "awb_output.h"

namespace libcamera::qcom {

/* CAMSS BG regions contain six normal and six saturated-statistics words. */
struct QtiAwbBgFrame {
	const uint32_t *regions;
	unsigned int bitDepth;
	unsigned int pixelsPerRegion;
	float lux;
	float mlcTrigger15;
	const QtiAwbFaceRectangle *face = nullptr;
};

struct QtiAwbFrontResult {
	uint32_t samples;
	uint32_t admitted;
	uint32_t mlcDetected;
	QtiAwbAgwStatistics agw;
	std::vector<QtiAwbDecision> scenes;
	QtiAwbAggregatedTarget target;
	QtiAwbTemporalResult filtered;
	QtiAwbGainResult adjusted;
	std::array<float, 3> gains;
	uint32_t cct;
	uint32_t lightId;
	QtiAwbFrameSkipState frameSkip;
	QtiAwbFaceFrameState faceFrame;
	QtiAwbFaceStatistics faceStatistics;
	QtiAwbFaceResult faceResult;
};

/* Normal streaming with sensor calibration and SFSubSmpV1 mode 0. */
class QtiAwbFront
{
public:
	static constexpr unsigned int Width = 64;
	static constexpr unsigned int Height = 48;

	explicit QtiAwbFront(QtiAwbFrontConfiguration config, QtiAwbCalibration calibration = {})
		: config_(std::move(config)), calibration_(std::move(calibration)),
		  reference_(calibratedReference()), locus_(reference_),
		  mlc_(config_.mlcDetection, config_.mlcExclusion),
		  temporal_(config_.temporal), gain_(config_.gain), frameSkip_(config_.frameSkip),
		  faceFrame_(config_.faceFrame), faceAnalysis_(config_.faceAnalysis)
	{
		reset();
	}

	uint32_t colourTemperature(QtiAwbPoint point) const
	{
		return static_cast<uint32_t>(locus_.evaluate(point).cct);
	}

	std::array<float, 3> initialGains() const { return qtiAwbRgbGains(initialPoint()); }

	std::array<float, 2> manualGains(float cct) const
	{
		auto gains = QtiAwbReferenceGains(reference_).fromCct(cct);
		return { gains.rg, gains.bg };
	}

	void reset()
	{
		QtiAwbPoint initial = initialPoint();
		mlc_.reset();
		temporal_.reset();
		frameSkip_.reset();
		faceFrame_.reset();
		faceAnalysis_.reset();
		analysis_ = {};
		previousTarget_ = previousFiltered_ = retainedTarget_ = initial;
	}

	QtiAwbFrontResult process(const QtiAwbBgFrame &frame)
	{
		auto faceState = faceFrame_.process(frame.face, Width, Height);
		if (!frameSkip_.beginFrame())
			analysis_ = analyze(frame, faceState);
		QtiAwbFrontResult result = analysis_;
		result.faceFrame = faceState;
		if (result.target.confidence && result.target.point.rg && result.target.point.bg)
			retainedTarget_ = result.target.point;
		float speed = (faceState.stable || faceState.speedRegistered) ? config_.faceFrame.convergenceSpeed : 0.0f;
		result.filtered = temporal_.run(frameSkip_.frameCount(), result.target.point, result.target.confidence,
			previousFiltered_, retainedTarget_, locus_, speed);
		auto factor = calibration_.factors()[locus_.evaluate(result.filtered.point).illuminant];
		QtiAwbPoint gainReference{ result.filtered.point.rg * (1.0f / factor.rg),
					   result.filtered.point.bg * (1.0f / factor.bg) };
		result.adjusted = gain_.run(frame.lux, result.filtered.point, gainReference, locus_);
		result.gains = qtiAwbRgbGains(result.adjusted.point);
		/* Process publishes the filtered CCT before gain adjustment. */
		result.cct = static_cast<uint32_t>(result.filtered.cct);
		result.lightId = qtiAwbLightId(result.cct);
		result.frameSkip = frameSkip_.finishFrame(result.target.point, previousTarget_);
		previousTarget_ = result.target.point;
		previousFiltered_ = result.filtered.point;
		return result;
	}

private:
	QtiAwbFrontResult analyze(const QtiAwbBgFrame &frame, const QtiAwbFaceFrameState &faceState)
	{
		QtiAwbFrontResult result{};
		/* The factory sampler fixes the tile offsets to a 64x48 grid. */
		result.samples = Width * Height / 4;
		mlc_.startFrame(frame.lux, result.samples, frame.mlcTrigger15,
			[this](auto geometry, auto coordinates) { return calibrateZone(geometry, coordinates); });
		std::vector<QtiAwbDetectionAccumulator> detectors(config_.scenes.size());
		std::vector<std::vector<QtiAwbDetectionZone>> zones(config_.scenes.size());
		for (unsigned int i = 0; i < config_.scenes.size(); i++)
			for (const auto &zone : config_.scenes[i].zones)
				zones[i].push_back({ zone.group, zone.geometry,
					calibrateZone(zone.geometry, qtiAwbEvaluateCoordinates(zone.coordinates, &frame.lux)) });
		QtiAwbAgwAccumulator accumulator;
		for (unsigned int i = 0; i < result.samples; i++) {
			unsigned int index = qtiAwbSampleIndex(i, Width);
			auto stat = qtiAwbParseBg(frame.regions + index * 12,
						frame.bitDepth, frame.pixelsPerRegion);
			if (qtiAwbScreen(stat, config_.screening) != QtiAwbRegionStatus::Valid)
				continue;
			result.admitted++;
			auto reference = locus_.evaluate({ stat.rg, stat.bg });
			QtiAwbRegion region{ stat.rg, stat.bg, reference.cct,
				config_.regionWeights.distanceWeight(frame.lux, reference.cct, reference.distance),
				config_.regionWeights.illuminantWeight(frame.lux, reference.cct), 1 };
			qtiAwbFilterZeroWeights(region);
			for (unsigned int s = 0; s < detectors.size(); s++)
				detectors[s].add(zones[s], region);
			result.mlcDetected += qtiAwbZoneContains(QtiAwbGeometry::Cct,
				mlc_.detectionCoordinates(), region.rg, region.bg, region.cct, region.valid);
			region.valid = mlc_.process(region.rg, region.bg, region.cct, region.valid).valid;
			accumulator.add(region);
		}
		mlc_.finishFrame(result.mlcDetected);
		result.agw = accumulator.result();
		QtiAwbSceneMetrics metrics{};
		metrics[0] = frame.lux;
		metrics[1] = locus_.evaluate(result.agw.weightedMean).cct;
		metrics[2] = qtiAwbCountRatio(result.agw.valid, result.samples);
		std::array<float, 1> confidence{};
		qtiAwbSceneValue(config_.agw.table, config_.agw.indices, metrics, confidence);
		std::vector<QtiAwbDecision> decisions{
			{ result.agw.weightedMean, confidence[0], 1, 1, 1 }
		};
		for (unsigned int i = 0; i < config_.scenes.size(); i++) {
			auto groups = detectors[i].result();
			auto sceneMetrics = qtiAwbSceneStatistics(metrics, groups, result.agw, result.samples, locus_);
			result.scenes.push_back(qtiAwbAnalyzeScene(config_.scenes[i].analysis, sceneMetrics,
				result.agw.weightedMean, groups, [this](auto point) { return calibratePoint(point); }));
			decisions.push_back(result.scenes.back());
		}
		if (faceState.stable) {
			result.faceStatistics = qtiAwbCollectFaceStatistics(
				config_.faceStatistics, faceState, frame.regions,
				Width, Height, frame.bitDepth, frame.pixelsPerRegion, frame.lux);
			result.faceResult = faceAnalysis_.process(
				result.faceStatistics, result.agw.weightedMean, frame.lux,
				metrics[1], result.admitted, Width * Height, locus_);
			decisions.push_back({ result.faceResult.point, result.faceResult.confidence,
					      0, 0, result.faceResult.weight });
		}
		result.target = qtiAwbAggregate(config_.aggregation, std::move(decisions), previousTarget_);
		return result;
	}

	QtiAwbPoint initialPoint() const
	{
		return qtiAwbInitialPoint(config_.initial, calibration_.forCct(config_.initial.cct));
	}

	std::array<QtiAwbPoint, 15> calibratedReference() const
	{
		auto reference = config_.reference;
		for (unsigned int i = 0; i < calibration_.factors().size(); i++)
			reference[i] = calibration_.toSensor(reference[i], i);
		return reference;
	}

	QtiAwbPoint calibratePoint(QtiAwbPoint point) const
	{
		return calibration_.toSensor(point, locus_.evaluate(point).illuminant);
	}

	QtiAwbCoordinates calibrateZone(QtiAwbGeometry geometry, QtiAwbCoordinates coordinates) const
	{
		if (geometry != QtiAwbGeometry::Cct)
			for (unsigned int i = 0; i < coordinates.size(); i += 2) {
				auto point = calibratePoint({ coordinates[i], coordinates[i + 1] });
				coordinates[i] = point.rg;
				coordinates[i + 1] = point.bg;
			}
		return coordinates;
	}

	QtiAwbFrontConfiguration config_;
	QtiAwbCalibration calibration_;
	std::array<QtiAwbPoint, 15> reference_;
	QtiAwbLocus locus_;
	QtiAwbImx520Mlc mlc_;
	QtiAwbTemporalConvergence temporal_;
	QtiAwbGainAdjustment gain_;
	QtiAwbFrameSkip frameSkip_;
	QtiAwbFaceFrame faceFrame_;
	QtiAwbFaceAnalysis faceAnalysis_;
	QtiAwbFrontResult analysis_{};
	QtiAwbPoint previousTarget_{};
	QtiAwbPoint previousFiltered_{};
	QtiAwbPoint retainedTarget_{};
};

} /* namespace libcamera::qcom */
