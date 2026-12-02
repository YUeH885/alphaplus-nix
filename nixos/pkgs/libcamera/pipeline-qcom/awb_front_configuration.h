/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <array>
#include <vector>

#include "awb_calibration.h"
#include "awb_gain_adjustment.h"
#include "awb_frame_skip.h"
#include "awb_face.h"
#include "awb_face_analysis.h"
#include "awb_mlc.h"
#include "awb_scenes.h"
#include "awb_statistics.h"
#include "awb_temporal.h"

namespace libcamera::qcom {

struct QtiAwbSceneZone {
	unsigned int group;
	QtiAwbGeometry geometry;
	QtiAwbCoordinateTable<1> coordinates;
};

struct QtiAwbFrontScene {
	QtiAwbSceneConfiguration analysis;
	std::vector<QtiAwbSceneZone> zones;
};

struct QtiAwbInitialConfiguration {
	std::array<float, 3> gains;
	float cct;
};

inline QtiAwbPoint qtiAwbInitialPoint(const QtiAwbInitialConfiguration &config,
				    QtiAwbPoint calibration)
{
	float red = config.gains[0] / calibration.rg;
	float blue = config.gains[2] / calibration.bg;
	return { config.gains[1] / red, config.gains[1] / blue };
}

struct QtiAwbFrontConfiguration {
	std::array<QtiAwbPoint, 15> reference;
	QtiAwbInitialConfiguration initial;
	QtiAwbCalibrationConfiguration calibration;
	QtiAwbScreening screening;
	QtiAwbRegionWeights regionWeights;
	QtiAwbCoordinateTable<1> mlcDetection;
	QtiAwbCoordinateTable<3> mlcExclusion;
	std::vector<QtiAwbFrontScene> scenes;
	QtiAwbSceneConfidence agw;
	QtiAwbAggregationConfiguration aggregation;
	QtiAwbTemporalConfiguration temporal;
	QtiAwbFrameSkipConfiguration frameSkip;
	QtiAwbFaceFrameConfiguration faceFrame;
	QtiAwbFaceStatisticsConfiguration faceStatistics;
	QtiAwbFaceAnalysisConfiguration faceAnalysis;
	QtiAwbGainConfiguration gain;
};

} /* namespace libcamera::qcom */
