/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "lg_awb_colour.h"

namespace libcamera::qcom {

struct RgbRatio { float r, b; };

static constexpr std::array<RgbRatio, 2> goldenImx363 = {{
	{ 0.49671701f, 0.57841599f },
	{ 0.77151698f, 0.35769400f }
}};

static constexpr std::array<RgbRatio, 2> goldenImx351 = {{
	{ 0.60429603f, 0.55656499f },
	{ 0.92985100f, 0.35342500f }
}};

static constexpr std::array<RgbRatio, 2> goldenS5k3m5 = {{
	{ 0.52828097f, 0.54978502f },
	{ 0.85263002f, 0.34289101f }
}};

inline std::array<RgbRatio, 2> getGoldenRefs(int sensorType)
{
	if (sensorType == 16)
		return goldenImx351;
	if (sensorType == 17)
		return goldenImx363;
	return goldenS5k3m5;
}

inline std::array<RgbRatio, 2> resolveCalibRefs(const LgAwbWhiteBalanceCalibration &calib, int sensorType)
{
	auto golden = getGoldenRefs(sensorType);
	std::array<RgbRatio, 2> refs = golden;
	if (calib.valid[0] && calib.measured[0].red > 1e-6f && calib.measured[0].blue > 1e-6f) {
		refs[0] = { calib.measured[0].red, calib.measured[0].blue };
	}
	if (calib.valid[1] && calib.measured[1].red > 1e-6f && calib.measured[1].blue > 1e-6f) {
		refs[1] = { calib.measured[1].red, calib.measured[1].blue };
	}
	return refs;
}

inline std::array<RgbRatio, 2> resolveCalibRefs(const std::array<RgbRatio, 2> &calib, int sensorType)
{
	(void)sensorType;
	return calib;
}

inline void goldenToCalRbRatio(float r_ratio, float b_ratio,
			       const std::array<RgbRatio, 2> &golden,
			       const std::array<RgbRatio, 2> &calib,
			       float &scale_r, float &scale_b)
{
	float scale_r0 = calib[0].r / golden[0].r;
	float scale_b0 = calib[0].b / golden[0].b;
	float scale_r1 = calib[1].r / golden[1].r;
	float scale_b1 = calib[1].b / golden[1].b;

	float d0 = std::sqrt((r_ratio - golden[0].r) * (r_ratio - golden[0].r) +
			     (b_ratio - golden[0].b) * (b_ratio - golden[0].b));
	float d1 = std::sqrt((r_ratio - golden[1].r) * (r_ratio - golden[1].r) +
			     (b_ratio - golden[1].b) * (b_ratio - golden[1].b));
	float d_sum = d0 + d1;
	float w0 = d_sum > 1e-6f ? d1 / d_sum : 0.5f;
	float w1 = d_sum > 1e-6f ? d0 / d_sum : 0.5f;

	scale_r = w0 * scale_r0 + w1 * scale_r1;
	scale_b = w0 * scale_b0 + w1 * scale_b1;
}

inline void calRbRatio(float r_ratio, float b_ratio,
		       const std::array<RgbRatio, 2> &golden,
		       const std::array<RgbRatio, 2> &calib,
		       float &scale_r, float &scale_b)
{
	float scale_r0 = golden[0].r / calib[0].r;
	float scale_b0 = golden[0].b / calib[0].b;
	float scale_r1 = golden[1].r / calib[1].r;
	float scale_b1 = golden[1].b / calib[1].b;

	float d0 = std::sqrt((r_ratio - calib[0].r) * (r_ratio - calib[0].r) +
			     (b_ratio - calib[0].b) * (b_ratio - calib[0].b));
	float d1 = std::sqrt((r_ratio - calib[1].r) * (r_ratio - calib[1].r) +
			     (b_ratio - calib[1].b) * (b_ratio - calib[1].b));
	float d_sum = d0 + d1;
	float w0 = d_sum > 1e-6f ? d1 / d_sum : 0.5f;
	float w1 = d_sum > 1e-6f ? d0 / d_sum : 0.5f;

	scale_r = w0 * scale_r0 + w1 * scale_r1;
	scale_b = w0 * scale_b0 + w1 * scale_b1;
}

struct FC4IqmState {
	enum class State : int {
		Uninitialized = 0,
		Ready = 2,
		InputSubmitted = 3,
		Processing = 4,
		OutputReady = 5,
	};

	friend constexpr bool operator==(State s, int val) { return static_cast<int>(s) == val; }
	friend constexpr bool operator==(int val, State s) { return val == static_cast<int>(s); }
	friend constexpr bool operator!=(State s, int val) { return static_cast<int>(s) != val; }
	friend constexpr bool operator!=(int val, State s) { return val != static_cast<int>(s); }

	static constexpr std::array<float, 7> kInitialHist{
		0.652881f, 0.384047f, 0.652881f, 0.0f, 0.0f, 0.0f, 0.0f
	};
	static constexpr std::array<float, 7> kInitialNew{
		0.652881f, 0.384047f, 0.652881f, 0.0f, 0.0f, 0.0f, 0.0f
	};

	static constexpr uint64_t kMinIntervalNs = 100'000'000ULL;
	static constexpr float kMaxLumaDiff = 4.0f;
	static constexpr float kAlpha = 0.6f;

	bool initialized = false;
	std::array<float, 7> historySlots = kInitialHist;
	std::array<float, 7> newSlots = kInitialNew;
	State state = State::Uninitialized;
	uint32_t updateCount = 0;
	uint64_t lastInputTimestampNs = 0;

	void reset()
	{
		initialized = true;
		historySlots = kInitialHist;
		newSlots = kInitialNew;
		state = State::Uninitialized;
		updateCount = 0;
		lastInputTimestampNs = 0;
	}

	bool canProcessInput(uint64_t timestampNs, uint32_t stableCount, float curLuma, float tgtLuma) const
	{
		if (state != State::Ready)
			return false;

		if (stableCount > 30) {
			if (stableCount % 30 != 0)
				return false;
		} else if (stableCount == 0) {
			if (std::abs(curLuma - tgtLuma) > kMaxLumaDiff)
				return false;
		}

		if (lastInputTimestampNs != 0 && timestampNs < lastInputTimestampNs + kMinIntervalNs)
			return false;

		return true;
	}

	void submitInput(uint64_t timestampNs, uint32_t stableCount)
	{
		(void)stableCount;
		lastInputTimestampNs = timestampNs;
		state = State::InputSubmitted;
	}

	void submitInference(const std::array<float, 7> &new_slots)
	{
		newSlots = new_slots;
		state = State::OutputReady;
	}

	bool getOutput(int finalClass = 0, float finalWeight = 0.0f, int sensorType = 17)
	{
		if (state != State::OutputReady)
			return false;

		for (size_t i = 0; i < 7; ++i)
			historySlots[i] = kAlpha * newSlots[i] + (1.0f - kAlpha) * historySlots[i];

		int encodedClass = finalClass;
		if ((sensorType == 16 && finalClass != 3) || finalClass == 5)
			encodedClass += 10;

		historySlots[3] = static_cast<float>(encodedClass * 10000) + finalWeight;
		state = State::Ready;
		updateCount++;
		return true;
	}

	std::array<float, 6> extractMetadata(const std::array<RgbRatio, 2> &golden,
					     const std::array<RgbRatio, 2> &calib) const
	{
		std::array<float, 6> meta{};
		float hist0 = historySlots[0];
		float hist1 = historySlots[1];
		float hist2 = historySlots[2];

		if (std::abs(hist1) <= 1e-6f)
			return meta;

		meta[0] = historySlots[3];
		meta[1] = historySlots[4];
		meta[4] = historySlots[5];
		meta[5] = historySlots[6];

		float ratio_r = hist0 / hist1;
		float ratio_b = hist2 / hist1;
		if (ratio_r > 0.0f && ratio_b > 0.0f) {
			float inv_r = 1.0f / ratio_r;
			float inv_b = 1.0f / ratio_b;
			float scale_r = 1.0f, scale_b = 1.0f;
			goldenToCalRbRatio(inv_r, inv_b, golden, calib, scale_r, scale_b);
			meta[2] = ratio_r / scale_r;
			meta[3] = ratio_b / scale_b;
		}
		return meta;
	}

	std::array<float, 4> getIqmTuple(const std::array<RgbRatio, 2> &golden,
					 const std::array<RgbRatio, 2> &calib) const
	{
		auto meta = extractMetadata(golden, calib);
		return { meta[1], meta[4], meta[2], meta[3] };
	}
};

} /* namespace libcamera::qcom */
