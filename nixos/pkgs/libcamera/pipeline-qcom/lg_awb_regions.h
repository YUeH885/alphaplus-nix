/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "lg_awb_aggregate.h"

namespace libcamera::qcom {

using LgAwbPolygon = std::array<LgAwbPoint, 8>;

class LgAwbPolygonGeometry
{
public:
	LgAwbPolygonGeometry() = default;

	explicit LgAwbPolygonGeometry(const LgAwbPolygon &points)
	{
		for (unsigned int i = 0; i < 6; i++) {
			auto a = points[i], b = points[i + 1], c = points[i + 2];
			if (a.x < 0.01f || a.y < 0.01f || b.x < 0.01f || b.y < 0.01f || c.x < 0.01f || c.y < 0.01f)
				break;
			float ux = b.x - a.x, uy = b.y - a.y, vx = c.x - a.x, vy = c.y - a.y;
			float first = lgAwbProduct(ux, vy), second = lgAwbProduct(uy, vx);
			if (second >= first - 1e-6f && second <= first + 1e-6f)
				continue;
			triangles_[count_++] = { a,
				{ std::min({ a.x, b.x, c.x }), std::min({ a.y, b.y, c.y }) },
				{ std::max({ a.x, b.x, c.x }), std::max({ a.y, b.y, c.y }) },
				ux, uy, vx, vy, second - first };
		}
	}

	bool contains(LgAwbPoint point) const
	{
		for (unsigned int i = 0; i < count_; i++) {
			const auto &t = triangles_[i];
			if (point.x < t.minimum.x || point.x > t.maximum.x ||
			    point.y < t.minimum.y || point.y > t.maximum.y)
				continue;
			float dx = point.x - t.origin.x, dy = point.y - t.origin.y;
			float v = (lgAwbProduct(dx, t.uy) - lgAwbProduct(dy, t.ux)) / t.denominator;
			float u = std::abs(t.ux) <= 1e-6f ? (dy - lgAwbProduct(t.vy, v)) / t.uy :
				(dx - lgAwbProduct(t.vx, v)) / t.ux;
			if (u > 0 && u < 1 && v > 0 && v < 1 && u + v < 1)
				return true;
		}
		return false;
	}

private:
	struct Triangle {
		LgAwbPoint origin, minimum, maximum;
		float ux, uy, vx, vy, denominator;
	};

	std::array<Triangle, 6> triangles_{};
	unsigned int count_ = 0;
};

struct LgAwbRncRegion {
	LgAwbPolygon points;
	LgAwbPoint offset;
	std::array<int16_t, 4> luxKnots;
	bool lumaGate;
	uint16_t lumaMode;
	float lumaThreshold;
};

struct LgAwbDtbRegion {
	LgAwbPolygon points;
	int16_t luxBoundary;
};

struct LgAwbRegionConfiguration {
	unsigned int rncCount;
	std::array<LgAwbRncRegion, 20> rnc;
	std::array<unsigned int, 2> dtbCount;
	std::array<std::array<LgAwbDtbRegion, 10>, 2> dtb;
};

struct LgAwbRegionCounters {
	std::array<uint16_t, 20> processed{}, shifted{}, dtb{};
	uint16_t rejected = 0;
};

class LgAwbExceptionRegions
{
public:
	explicit LgAwbExceptionRegions(const LgAwbRegionConfiguration &config)
		: config_(config)
	{
		/* Region vertices are immutable; lux changes only activation and shift rates. */
		for (unsigned int i = 0; i < config_.rncCount; i++)
			rncGeometry_[i] = LgAwbPolygonGeometry(config_.rnc[i].points);
		for (unsigned int group = 0; group < config_.dtbCount.size(); group++)
			for (unsigned int i = 0; i < config_.dtbCount[group]; i++)
				dtbGeometry_[group][i] = LgAwbPolygonGeometry(config_.dtb[group][i].points);
	}

	void setLux(int lux)
	{
		lux_ = lux;
		counters_ = {};
		for (unsigned int i = 0; i < config_.rncCount; i++) {
			const auto &knots = config_.rnc[i].luxKnots;
			if (lux <= knots[0] || (lux > knots[2] && lux >= knots[3]))
				scales_[i] = 10000;
			else if (lux < knots[1])
				scales_[i] = 1.0f / (static_cast<float>(lux - knots[0]) / (knots[1] - knots[0]));
			else if (lux <= knots[2])
				scales_[i] = 1;
			else
				scales_[i] = 1.0f / (1.0f - static_cast<float>(lux - knots[2]) / (knots[3] - knots[2]));
		}
	}

	uint16_t classify(LgAwbGraySample &sample)
	{
		LgAwbPoint original{ sample.colour.x, sample.colour.y };
		uint16_t label = 20;
		for (unsigned int i = 0; i < config_.rncCount; i++) {
			const auto &region = config_.rnc[i];
			if (scales_[i] > 3000 || (region.lumaGate &&
			    ((region.lumaMode == 0 && sample.luma > region.lumaThreshold) ||
			     (region.lumaMode == 1 && sample.luma < region.lumaThreshold))))
				continue;
			if (!rncGeometry_[i].contains(original))
				continue;
			label = i;
			if (sample.colour.x + region.offset.x < 0 || sample.colour.y + region.offset.y < 0) {
				sample.colour = {};
				sample.valid = 0;
				label = 20;
				counters_.rejected++;
			}
		}
		for (unsigned int group = 0; group < config_.dtbCount.size(); group++)
			for (unsigned int i = 0; i < config_.dtbCount[group]; i++) {
				const auto &region = config_.dtb[group][i];
				if ((group == 0 && lux_ < region.luxBoundary) || (group == 1 && lux_ > region.luxBoundary))
					continue;
				if (dtbGeometry_[group][i].contains(original)) {
					counters_.dtb[10 * group + i]++;
					return label;
				}
			}
		return label;
	}

	bool shift(LgAwbGraySample &sample, unsigned int label)
	{
		if (label == 20 || scales_[label] >= 10000)
			return false;
		bool apply = static_cast<float>(counters_.processed[label]) / scales_[label] >
			static_cast<float>(counters_.shifted[label]) - 1e-6f;
		if (apply) {
			sample.colour.x += config_.rnc[label].offset.x;
			sample.colour.y += config_.rnc[label].offset.y;
			counters_.shifted[label]++;
		}
		counters_.processed[label]++;
		return apply;
	}

	const LgAwbRegionCounters &counters() const { return counters_; }
	const std::array<float, 20> &scales() const { return scales_; }

private:
	LgAwbRegionConfiguration config_;
	std::array<LgAwbPolygonGeometry, 20> rncGeometry_;
	std::array<std::array<LgAwbPolygonGeometry, 10>, 2> dtbGeometry_;
	LgAwbRegionCounters counters_;
	std::array<float, 20> scales_{};
	int lux_ = 0;
};

} /* namespace libcamera::qcom */
