/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "awb_locus.h"
#include "awb_statistics.h"
#include "awb_triggers.h"

namespace libcamera::qcom {

struct QtiAwbFaceRectangle {
	float x, y, width, height;
};

inline QtiAwbFaceRectangle qtiAwbNormalizeFace(QtiAwbFaceRectangle face,
					    QtiAwbFaceRectangle crop,
					    float imageWidth, float imageHeight)
{
	if (crop.x >= 0 && crop.y >= 0 && crop.width > 0 && crop.height > 0) {
		float left = std::min(std::max(face.x - crop.x, 0.0f), crop.width);
		float top = std::min(std::max(face.y - crop.y, 0.0f), crop.height);
		float right = std::max((face.x + face.width) - crop.x, 0.0f);
		float bottom = std::max((face.y + face.height) - crop.y, 0.0f);
		return { left / crop.width, top / crop.height,
			 std::min(right - left, crop.width - left) / crop.width,
			 std::min(bottom - top, crop.height - top) / crop.height };
	}
	if (imageWidth > 0 && imageHeight > 0)
		return { face.x / imageWidth, face.y / imageHeight,
			 face.width / imageWidth, face.height / imageHeight };
	return {};
}

struct QtiAwbFaceFrameConfiguration {
	float halfWidth, halfHeight;
	int32_t detectionFrames, absenceFrames;
	float convergenceSpeed;
};

struct QtiAwbFaceFrameState {
	float left, right, top, bottom;
	int32_t detectedFrames, absentFrames;
	uint32_t speedRegistered, stable;
};

class QtiAwbFaceFrame
{
public:
	explicit QtiAwbFaceFrame(QtiAwbFaceFrameConfiguration config)
		: config_(config)
	{
	}

	void reset() { state_ = {}; }

	QtiAwbFaceFrameState process(const QtiAwbFaceRectangle *face,
				     unsigned int columns, unsigned int rows)
	{
		state_.left = state_.right = state_.top = state_.bottom = 0;
		if (face) {
			state_.stable = state_.detectedFrames >= config_.detectionFrames;
			state_.detectedFrames = std::min(state_.detectedFrames + 1, config_.detectionFrames);
			state_.absentFrames = 0;
			/* Preserve the separate products used by the factory ROI arithmetic. */
			volatile float centerX = std::fma(face->width, 0.5f, face->x) * columns;
			volatile float centerY = std::fma(face->height, 0.5f, face->y) * rows;
			volatile float halfWidth = (face->width * columns) * config_.halfWidth;
			volatile float halfHeight = (face->height * rows) * config_.halfHeight;
			state_.left = std::max((centerX - halfWidth) + 0.5f, 0.0f);
			state_.right = std::min((centerX + halfWidth) + 0.5f, float(columns - 1));
			state_.top = std::max((centerY - halfHeight) + 0.5f, 0.0f);
			state_.bottom = std::min((centerY + halfHeight) + 0.5f, float(rows - 1));
		} else {
			state_.stable = state_.detectedFrames = 0;
			state_.absentFrames = std::min(state_.absentFrames + 1, config_.absenceFrames);
		}
		state_.speedRegistered = state_.absentFrames > 0 && state_.absentFrames < config_.absenceFrames;
		return state_;
	}

private:
	QtiAwbFaceFrameConfiguration config_;
	QtiAwbFaceFrameState state_{};
};

struct QtiAwbFaceStatisticsConfiguration {
	QtiAwbTriggerTable<1, 3> minimumRgb;
	QtiAwbTriggerTable<1, 3> maximumRgb;
};

struct QtiAwbFaceStatistics {
	QtiAwbPoint mean;
	uint32_t count;
};

inline QtiAwbFaceStatistics qtiAwbCollectFaceStatistics(
	const QtiAwbFaceStatisticsConfiguration &config, const QtiAwbFaceFrameState &frame,
	const uint32_t *bg, unsigned int columns, unsigned int rows,
	unsigned int bitDepth, unsigned int pixels, float lux)
{
	QtiAwbFaceStatistics result{};
	if (!frame.stable)
		return result;
	auto minimum = qtiAwbEvaluateTrigger(config.minimumRgb, &lux);
	auto maximum = qtiAwbEvaluateTrigger(config.maximumRgb, &lux);
	for (unsigned int i = 0; i < columns * rows; i++) {
		float x = i % columns, y = i / columns;
		if (x < frame.left || x > frame.right || y < frame.top || y > frame.bottom)
			continue;
		auto stat = qtiAwbParseBg(bg + i * 12, bitDepth, pixels);
		bool valid = true;
		for (unsigned int channel = 0; channel < stat.rgb.size(); channel++)
			if (stat.rgb[channel] <= minimum[channel] || stat.rgb[channel] >= maximum[channel])
				valid = false;
		if (valid) {
			result.mean.rg += stat.rg;
			result.mean.bg += stat.bg;
			result.count++;
		}
	}
	if (result.count) {
		result.mean.rg /= result.count;
		result.mean.bg /= result.count;
	}
	return result;
}

} /* namespace libcamera::qcom */
