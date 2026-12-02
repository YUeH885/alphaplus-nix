/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "lg_awb_types.h"

namespace libcamera::qcom {

using LgAwbRegionWeights = std::array<std::array<float, 29>, 5>;
using LgAwbScreenCounters = std::array<uint16_t, 7>;

struct LgAwbStatisticsConfiguration {
	float minimumRgb, maximumRgb, boundaryMargin;
	std::array<int16_t, 24> luxKnots;
	std::array<std::array<std::array<int16_t, 29>, 5>, 24> regionWeights;
};

struct LgAwbBgStatistics {
	static constexpr unsigned int Regions = 64 * 48;
	unsigned int bitDepth = 14;
	std::array<LgAwbRgb, Regions> rgb{};

	void update(const uint32_t *regions, unsigned int depth,
		    unsigned int startupMode, unsigned int regionCount)
	{
		if (startupMode == 1 || !regionCount)
			return;
		bitDepth = depth ? depth : 14;
		unsigned int scale = 1U << (bitDepth > 8 ? bitDepth - 8 : 0);
		for (unsigned int i = 0; i < rgb.size(); i++) {
			/* CAMSS supplies six normal words followed by six saturated-statistics words. */
			const uint32_t *region = regions + i * 12;
			uint32_t red = region[4] & 0xffff;
			uint32_t blue = region[4] >> 16;
			uint32_t green = (region[5] & 0xffff) + (region[5] >> 16);
			if (!red || !blue || !green) {
				rgb[i] = {};
				continue;
			}
			rgb[i] = { static_cast<float>(region[0]) / (red * scale),
				   static_cast<float>(region[2] + region[3]) / (green * scale),
				   static_cast<float>(region[1]) / (blue * scale) };
		}
	}
};

class LgAwbStatistics
{
public:
	explicit LgAwbStatistics(const LgAwbStatisticsConfiguration &config)
		: config_(config)
	{
	}

	unsigned int luxRegion(int lux) const
	{
		return std::lower_bound(config_.luxKnots.begin(), config_.luxKnots.end(), lux) -
		       config_.luxKnots.begin();
	}

	LgAwbRegionWeights weights(int lux) const
	{
		unsigned int region = luxRegion(lux);
		unsigned int first = region ? region - 1 : 0;
		unsigned int last = std::min<unsigned int>(region, config_.luxKnots.size() - 1);
		float coefficient = first == last ? 0 :
			static_cast<float>(lux - config_.luxKnots[first]) /
			(config_.luxKnots[last] - config_.luxKnots[first]);
		LgAwbRegionWeights result;
		for (unsigned int group = 0; group < result.size(); group++)
			for (unsigned int category = 0; category < result[group].size(); category++) {
				float a = config_.regionWeights[first][group][category];
				float b = config_.regionWeights[last][group][category];
				/* The factory rounds multiplication before addition. */
				volatile float product = coefficient * (b - a);
				result[group][category] = a + product;
			}
		return result;
	}

	bool screen(const LgAwbXyY &xyY, const LgAwbRgb &rgb,
		    LgAwbScreenCounters &counters) const
	{
		if (std::abs(xyY.x) <= 1e-6f && std::abs(xyY.y) <= 1e-6f && std::abs(xyY.luma) <= 1e-6f) {
			counters[0]++;
			return false;
		}
		if (std::any_of(rgb.begin(), rgb.end(), [this](float value) { return value > config_.maximumRgb; })) {
			counters[1]++;
			counters[6]++;
			return false;
		}
		if (std::any_of(rgb.begin(), rgb.end(), [this](float value) { return value < config_.minimumRgb; })) {
			counters[2]++;
			counters[5]++;
			return false;
		}
		if (std::any_of(rgb.begin(), rgb.end(), [this](float value) { return value > config_.maximumRgb - config_.boundaryMargin; }))
			counters[6]++;
		else if (std::any_of(rgb.begin(), rgb.end(), [this](float value) { return value < config_.minimumRgb + config_.boundaryMargin; }))
			counters[5]++;
		return true;
	}

private:
	LgAwbStatisticsConfiguration config_;
};

inline unsigned int lgAwbNearestReference(const std::array<LgAwbPoint, 6> &reference, LgAwbPoint point)
{
	unsigned int nearest = 0;
	float shortest = 0;
#if defined(__aarch64__)
	std::array<float, 6> distances{};
	std::array<float, 6> x{}, y{};
	for (unsigned int i = 0; i < x.size(); ++i) {
		x[i] = reference[i].x;
		y[i] = reference[i].y;
	}
	float32x4_t dx4 = vsubq_f32(vld1q_f32(x.data()), vdupq_n_f32(point.x));
	float32x4_t dy4 = vsubq_f32(vld1q_f32(y.data()), vdupq_n_f32(point.y));
	float32x4_t xx4 = vmulq_f32(dx4, dx4);
	float32x4_t yy4 = vmulq_f32(dy4, dy4);
	/* Keep each product rounded before the separate addition, as in the factory path. */
	asm volatile("" : "+w"(xx4), "+w"(yy4) : : "memory");
	float32x4_t distance4 = vsqrtq_f32(vaddq_f32(xx4, yy4));
	vst1q_f32(distances.data(), distance4);
	float32x2_t dx2 = vsub_f32(vld1_f32(x.data() + 4), vdup_n_f32(point.x));
	float32x2_t dy2 = vsub_f32(vld1_f32(y.data() + 4), vdup_n_f32(point.y));
	float32x2_t xx2 = vmul_f32(dx2, dx2);
	float32x2_t yy2 = vmul_f32(dy2, dy2);
	asm volatile("" : "+w"(xx2), "+w"(yy2) : : "memory");
	float32x2_t distance2 = vsqrt_f32(vadd_f32(xx2, yy2));
	vst1_f32(distances.data() + 4, distance2);
	for (unsigned int i = 0; i < reference.size(); i++) {
		if (!i || distances[i] < shortest) {
			shortest = distances[i];
			nearest = i;
		}
	}
	return nearest;
#else
	for (unsigned int i = 0; i < reference.size(); i++) {
		float dx = reference[i].x - point.x;
		float dy = reference[i].y - point.y;
		/* The SIMD factory path rounds both squares before the sum and square root. */
		volatile float xx = dx * dx;
		volatile float yy = dy * dy;
		float distance = std::sqrt(xx + yy);
		if (!i || distance < shortest) {
			shortest = distance;
			nearest = i;
		}
	}
	return nearest;
#endif
}

} /* namespace libcamera::qcom */
