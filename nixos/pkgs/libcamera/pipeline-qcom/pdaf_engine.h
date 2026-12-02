/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

#include <libcamera/geometry.h>
#include <libcamera/transform.h>

namespace libcamera::qcom {

enum class PdafLayout {
	/* IMX363 Dual-PD: even column = Left, odd column = Right. */
	DualPdColLR,
	/*
	 * S5K3M5 sparse tail-mode (4x8 buffer block pattern):
	 *   row % 8 in {0, 6} -> top row = Right, bottom row = Left
	 *   row % 8 in {2, 4} -> top row = Left,  bottom row = Right
	 */
	SparseS5k3m5Row8,
};

struct PdafModeSpec {
	Size sensorSize;
	uint8_t vc;
	uint8_t dt;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	double dccScale;
	PdafLayout layout;
	/* Normalized vertical FOV window within the full active sensor array. */
	double vCropStart;
	double vCropHeight;
};

struct PdafResult {
	bool valid = false;
	double phasePx = 0.0;
	double confidence = 0.0;
	double energy = 0.0;
	double dcc = 0.0;
	/* Signed delta in LG AF step / position units (targetStep = currentStep + defocusSteps). */
	double defocusSteps = 0.0;
	uint32_t sequence = 0;
};

struct PdafRoiSlice {
	uint32_t offsetY = 0;
	uint32_t copyLines = 0;
	uint32_t xStart = 0;
	uint32_t xEnd = 0;
	double centerNx = 0.5;
	double centerNy = 0.5;
};

class PdafCalibration
{
public:
	static constexpr std::size_t kEepromPayloadBytes = 992;
	static constexpr std::size_t kEepromBlockBytes = kEepromPayloadBytes + 2;
	static constexpr unsigned int kGainW = 17;
	static constexpr unsigned int kGainH = 13;
	static constexpr unsigned int kGainPoints = kGainW * kGainH;
	static constexpr unsigned int kDccW = 8;
	static constexpr unsigned int kDccH = 6;
	static constexpr unsigned int kDccPoints = kDccW * kDccH;

	static std::optional<PdafCalibration>
	parseEepromBlock(const std::array<uint8_t, kEepromBlockBytes> &block)
	{
		uint32_t sum = 0;
		for (std::size_t i = 0; i < kEepromPayloadBytes; ++i)
			sum += block[i];
		uint16_t stored = (static_cast<uint16_t>(block[kEepromPayloadBytes]) << 8) |
				  static_cast<uint16_t>(block[kEepromPayloadBytes + 1]);
		if (!sum || (sum & 0xffffU) != stored)
			return std::nullopt;

		auto readBe16 = [&block](std::size_t off) -> uint16_t {
			return (static_cast<uint16_t>(block[off]) << 8) |
			       static_cast<uint16_t>(block[off + 1]);
		};

		uint16_t ver = readBe16(0);
		uint16_t gw = readBe16(2);
		uint16_t gh = readBe16(4);
		if (ver != 4 || gw != kGainW || gh != kGainH)
			return std::nullopt;

		PdafCalibration cal;
		cal.checksum_ = stored;

		std::size_t off = 6;
		for (unsigned int i = 0; i < kGainPoints; ++i, off += 2) {
			uint16_t v = readBe16(off);
			if (v < 128 || v > 4096)
				return std::nullopt;
			cal.leftGain_[i] = static_cast<float>(v) / 256.0f;
		}
		for (unsigned int i = 0; i < kGainPoints; ++i, off += 2) {
			uint16_t v = readBe16(off);
			if (v < 128 || v > 4096)
				return std::nullopt;
			cal.rightGain_[i] = static_cast<float>(v) / 256.0f;
		}

		uint16_t qShift = readBe16(off);
		uint16_t dw = readBe16(off + 2);
		uint16_t dh = readBe16(off + 4);
		off += 6;
		if (qShift > 12 || dw != kDccW || dh != kDccH)
			return std::nullopt;

		cal.qShift_ = qShift;
		const float scale = static_cast<float>(1U << qShift);
		for (unsigned int i = 0; i < kDccPoints; ++i, off += 2) {
			uint16_t v = readBe16(off);
			if (!v)
				return std::nullopt;
			cal.dcc_[i] = static_cast<float>(v) / scale;
		}

		return cal;
	}

	uint16_t checksum() const { return checksum_; }
	unsigned int qShift() const { return qShift_; }

	float sampleGainL(double nx, double ny) const
	{
		return sampleBilinear(leftGain_.data(), kGainW, kGainH, nx, ny);
	}

	float sampleGainR(double nx, double ny) const
	{
		return sampleBilinear(rightGain_.data(), kGainW, kGainH, nx, ny);
	}

	double sampleDcc(double nx, double ny) const
	{
		return static_cast<double>(sampleBilinear(dcc_.data(), kDccW, kDccH, nx, ny));
	}

private:
	static float sampleBilinear(const float *grid, unsigned int w, unsigned int h,
				    double nx, double ny)
	{
		double gx = std::clamp(nx, 0.0, 1.0) * (w - 1);
		double gy = std::clamp(ny, 0.0, 1.0) * (h - 1);
		unsigned int x0 = static_cast<unsigned int>(std::floor(gx));
		unsigned int y0 = static_cast<unsigned int>(std::floor(gy));
		unsigned int x1 = std::min(x0 + 1, w - 1);
		unsigned int y1 = std::min(y0 + 1, h - 1);
		float fx = static_cast<float>(gx - x0);
		float fy = static_cast<float>(gy - y0);
		float v00 = grid[y0 * w + x0];
		float v10 = grid[y0 * w + x1];
		float v01 = grid[y1 * w + x0];
		float v11 = grid[y1 * w + x1];
		float top = v00 * (1.0f - fx) + v10 * fx;
		float bot = v01 * (1.0f - fx) + v11 * fx;
		return top * (1.0f - fy) + bot * fy;
	}

	uint16_t checksum_ = 0;
	unsigned int qShift_ = 0;
	std::array<float, kGainPoints> leftGain_{};
	std::array<float, kGainPoints> rightGain_{};
	std::array<float, kDccPoints> dcc_{};
};

class PdafEngine
{
public:
	static PdafRoiSlice planSlice(const PdafModeSpec &mode,
				      double normX, double normY,
				      double normW, double normH)
	{
		PdafRoiSlice slice;
		normX = std::clamp(normX, 0.0, 0.9);
		normY = std::clamp(normY, 0.0, 0.9);
		normW = std::clamp(normW, 0.15, 1.0 - normX);
		normH = std::clamp(normH, 0.10, 1.0 - normY);

		/*
		 * Keep the slice compact (<= 64 rows, 8-row aligned) so DMA copy
		 * and vertically binned correlation finish in < 0.5 ms per frame
		 * without starving 60 fps stats processing.
		 */
		constexpr uint32_t kMaxLines = 64;
		constexpr uint32_t kMinLines = 24;
		uint32_t lines = static_cast<uint32_t>(std::lround(normH * mode.height));
		lines = std::clamp(lines, kMinLines, std::min(kMaxLines, mode.height));
		lines = (lines / 8) * 8;
		if (lines < 16)
			lines = std::min<uint32_t>(16, mode.height & ~7U);

		double centerY = (normY + 0.5 * normH) * mode.height;
		int startY = static_cast<int>(std::lround(centerY - 0.5 * lines));
		startY = std::clamp(startY, 0, static_cast<int>(mode.height - lines));
		startY = (startY / 8) * 8;

		uint32_t minCols = mode.layout == PdafLayout::DualPdColLR ? 256U : 96U;
		uint32_t maxCols = mode.layout == PdafLayout::DualPdColLR ? 1024U : 320U;
		uint32_t x0 = static_cast<uint32_t>(std::floor(normX * mode.width)) & ~7U;
		uint32_t x1 = (static_cast<uint32_t>(std::ceil((normX + normW) * mode.width)) + 7U) & ~7U;
		x1 = std::min(x1, mode.width & ~7U);
		if (x1 > x0 && x1 - x0 > maxCols) {
			uint32_t cx = (x0 + x1) / 2;
			x0 = (cx > maxCols / 2 ? cx - maxCols / 2 : 0) & ~7U;
			x1 = std::min(mode.width & ~7U, x0 + maxCols);
		}
		if (x1 <= x0 || x1 - x0 < minCols) {
			uint32_t cx = static_cast<uint32_t>(std::lround((normX + 0.5 * normW) * mode.width));
			uint32_t half = minCols / 2;
			x0 = cx > half ? (cx - half) & ~7U : 0;
			x1 = std::min(mode.width & ~7U, x0 + minCols);
			if (x1 - x0 < minCols && x1 >= minCols)
				x0 = (x1 - minCols) & ~7U;
		}

		slice.offsetY = static_cast<uint32_t>(startY);
		slice.copyLines = lines;
		slice.xStart = x0;
		slice.xEnd = x1;
		slice.centerNx = (0.5 * (x0 + x1)) / mode.width;
		slice.centerNy = mode.vCropStart +
				 ((startY + 0.5 * lines) / mode.height) * mode.vCropHeight;
		return slice;
	}

	static PdafResult compute(const PdafCalibration &cal,
				  const PdafModeSpec &mode,
				  const uint8_t *rawData,
				  const PdafRoiSlice &slice,
				  Transform transform)
	{
		PdafResult out;
		if (!rawData || slice.copyLines < 8 || slice.xEnd <= slice.xStart)
			return out;

		const bool hflip = !!(transform & Transform::HFlip);
		const bool vflip = !!(transform & Transform::VFlip);
		const double nyMidRaw = slice.centerNy;
		const double nyMid = vflip ? (1.0 - nyMidRaw) : nyMidRaw;

		std::vector<uint16_t> unpacked(slice.xEnd - slice.xStart);

		if (mode.layout == PdafLayout::DualPdColLR) {
			const unsigned int pairs = (slice.xEnd - slice.xStart) / 2;
			constexpr int kMaxShift = 16;
			constexpr unsigned int kMargin = kMaxShift + 2;
			if (pairs <= 2 * kMargin + 16)
				return out;

			/*
			 * Precompute 1D gain curves across the ROI width at slice midpoint
			 * (gain map varies smoothly over a <=64-line band) and vertically
			 * average every 8 rows into super-rows to suppress shot noise and
			 * keep correlation under 0.3 ms at 60 fps.
			 */
			std::vector<float> gainL(pairs), gainR(pairs);
			for (unsigned int p = 0; p < pairs; ++p) {
				double nxRaw = (slice.xStart + 2.0 * p + 1.0) / mode.width;
				double nx = hflip ? (1.0 - nxRaw) : nxRaw;
				gainL[p] = cal.sampleGainL(nx, nyMid);
				gainR[p] = cal.sampleGainR(nx, nyMid);
			}

			constexpr uint32_t kBandRows = 8;
			std::vector<float> bandL(pairs), bandR(pairs);
			std::vector<float> fL(pairs - 2), fR(pairs - 2);
			std::array<double, 2 * kMaxShift + 1> sad{};
			double energySum = 0.0;
			uint64_t energyCount = 0;

			for (uint32_t r0 = 0; r0 + kBandRows <= slice.copyLines; r0 += kBandRows) {
				std::fill(bandL.begin(), bandL.end(), 0.0f);
				std::fill(bandR.begin(), bandR.end(), 0.0f);

				for (uint32_t dr = 0; dr < kBandRows; ++dr) {
					unpackRaw10Slice(rawData + static_cast<std::size_t>(r0 + dr) * mode.stride,
							 slice.xStart, slice.xEnd, unpacked.data());
					for (unsigned int p = 0; p < pairs; ++p) {
						float rawA = std::max(0.0f, static_cast<float>(unpacked[2 * p]) - 64.0f);
						float rawB = std::max(0.0f, static_cast<float>(unpacked[2 * p + 1]) - 64.0f);
						if (hflip) {
							bandL[p] += rawB;
							bandR[p] += rawA;
						} else {
							bandL[p] += rawA;
							bandR[p] += rawB;
						}
					}
				}

				const float invBand = 1.0f / static_cast<float>(kBandRows);
				for (unsigned int p = 0; p < pairs; ++p) {
					bandL[p] *= invBand * gainL[p];
					bandR[p] *= invBand * gainR[p];
				}

				const unsigned int n = pairs - 2;
				for (unsigned int i = 0; i < n; ++i) {
					fL[i] = bandL[i + 2] - bandL[i];
					fR[i] = bandR[i + 2] - bandR[i];
				}
				const unsigned int x0 = kMargin;
				const unsigned int x1 = n - kMargin;
				for (unsigned int x = x0; x < x1; ++x)
					energySum += std::abs(fL[x]) + std::abs(fR[x]);
				energyCount += (x1 - x0);

				for (int s = -kMaxShift; s <= kMaxShift; ++s) {
					float acc = 0.0f;
					for (unsigned int x = x0; x < x1; ++x)
						acc += std::abs(fL[x] - fR[static_cast<int>(x) + s]);
					sad[s + kMaxShift] += acc;
				}
			}

			finishSad(sad.data(), kMaxShift, energySum / std::max<uint64_t>(energyCount, 1),
				  2.5, 0.14, cal, mode, slice, hflip, vflip, out);
		} else {
			/* S5K3M5 8-row sparse pattern: pair adjacent even/odd rows by mod-8 phase. */
			const unsigned int w = slice.xEnd - slice.xStart;
			constexpr int kMaxShift = 6;
			constexpr unsigned int kMargin = kMaxShift + 2;
			if (w <= 2 * kMargin + 16)
				return out;

			std::vector<float> gainL(w), gainR(w);
			for (unsigned int i = 0; i < w; ++i) {
				double nxRaw = (slice.xStart + i + 0.5) / mode.width;
				double nx = hflip ? (1.0 - nxRaw) : nxRaw;
				gainL[i] = cal.sampleGainL(nx, nyMid);
				gainR[i] = cal.sampleGainR(nx, nyMid);
			}

			std::vector<uint16_t> unpackedTop(w), unpackedBot(w);
			std::vector<float> lRow(w), rRow(w);
			std::array<double, 2 * kMaxShift + 1> sad{};
			double energySum = 0.0;
			uint64_t energyCount = 0;

			for (uint32_t r = 0; r + 1 < slice.copyLines; ++r) {
				uint32_t absY = slice.offsetY + r;
				if (absY & 1U)
					continue;
				uint32_t m8 = absY & 7U;
				unpackRaw10Slice(rawData + static_cast<std::size_t>(r) * mode.stride,
						 slice.xStart, slice.xEnd, unpackedTop.data());
				unpackRaw10Slice(rawData + static_cast<std::size_t>(r + 1) * mode.stride,
						 slice.xStart, slice.xEnd, unpackedBot.data());

				bool topIsRight = (m8 == 0 || m8 == 6);
				if (hflip)
					topIsRight = !topIsRight;
				const uint16_t *rawL = topIsRight ? unpackedBot.data() : unpackedTop.data();
				const uint16_t *rawR = topIsRight ? unpackedTop.data() : unpackedBot.data();

				float sumL = 0.0f, sumR = 0.0f;
				for (unsigned int i = 0; i < w; ++i) {
					lRow[i] = std::max(0.0f, static_cast<float>(rawL[i]) - 64.0f) * gainL[i];
					rRow[i] = std::max(0.0f, static_cast<float>(rawR[i]) - 64.0f) * gainR[i];
					sumL += lRow[i];
					sumR += rRow[i];
				}
				float meanL = sumL / static_cast<float>(w);
				float meanR = sumR / static_cast<float>(w);
				for (unsigned int i = 0; i < w; ++i) {
					lRow[i] -= meanL;
					rRow[i] -= meanR;
				}

				const unsigned int x0 = kMargin;
				const unsigned int x1 = w - kMargin;
				for (unsigned int x = x0; x < x1; ++x)
					energySum += std::abs(lRow[x]) + std::abs(rRow[x]);
				energyCount += (x1 - x0);

				for (int s = -kMaxShift; s <= kMaxShift; ++s) {
					float acc = 0.0f;
					for (unsigned int x = x0; x < x1; ++x)
						acc += std::abs(lRow[x] - rRow[static_cast<int>(x) + s]);
					sad[s + kMaxShift] += acc;
				}
			}

			finishSad(sad.data(), kMaxShift, energySum / std::max<uint64_t>(energyCount, 1),
				  5.0, 0.12, cal, mode, slice, hflip, vflip, out);
		}

		return out;
	}

private:
	static void unpackRaw10Slice(const uint8_t *rowBytes,
				     uint32_t xStart, uint32_t xEnd,
				     uint16_t *out)
	{
		uint32_t gStart = xStart / 4;
		uint32_t gEnd = xEnd / 4;
		uint16_t *dst = out;
		for (uint32_t g = gStart; g < gEnd; ++g) {
			const uint8_t *p = rowBytes + static_cast<std::size_t>(g) * 5;
			uint8_t lsb = p[4];
			dst[0] = static_cast<uint16_t>((p[0] << 2) | (lsb & 0x03U));
			dst[1] = static_cast<uint16_t>((p[1] << 2) | ((lsb >> 2) & 0x03U));
			dst[2] = static_cast<uint16_t>((p[2] << 2) | ((lsb >> 4) & 0x03U));
			dst[3] = static_cast<uint16_t>((p[3] << 2) | ((lsb >> 6) & 0x03U));
			dst += 4;
		}
	}

	static void finishSad(const double *sad, int maxShift, double energy,
			      double minEnergy, double minConf,
			      const PdafCalibration &cal,
			      const PdafModeSpec &mode,
			      const PdafRoiSlice &slice,
			      bool hflip, bool vflip,
			      PdafResult &out)
	{
		const int count = 2 * maxShift + 1;
		int bestIdx = 0;
		double minVal = sad[0];
		double maxVal = sad[0];
		for (int i = 1; i < count; ++i) {
			if (sad[i] < minVal) {
				minVal = sad[i];
				bestIdx = i;
			}
			if (sad[i] > maxVal)
				maxVal = sad[i];
		}

		double phase = static_cast<double>(bestIdx - maxShift);
		if (bestIdx > 0 && bestIdx < count - 1) {
			double ym = sad[bestIdx - 1];
			double y0 = sad[bestIdx];
			double yp = sad[bestIdx + 1];
			double denom = ym - 2.0 * y0 + yp;
			if (denom > 1e-6)
				phase += 0.5 * (ym - yp) / denom;
		}
		if (hflip)
			phase = -phase;

		double conf = maxVal > 1e-6 ? (maxVal - minVal) / maxVal : 0.0;
		double nx = hflip ? (1.0 - slice.centerNx) : slice.centerNx;
		double ny = vflip ? (1.0 - slice.centerNy) : slice.centerNy;
		double dcc = cal.sampleDcc(nx, ny) * mode.dccScale;

		out.phasePx = std::clamp(phase, -28.0, 28.0);
		out.confidence = conf;
		out.energy = energy;
		out.dcc = dcc;
		out.defocusSteps = out.phasePx * dcc;
		out.valid = (energy >= minEnergy) && (conf >= minConf) &&
			    (bestIdx > 0 && bestIdx < count - 1);
	}
};

} /* namespace libcamera::qcom */
