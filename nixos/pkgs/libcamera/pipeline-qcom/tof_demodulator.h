/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * Copyright (C) 2026 The LM-G820N Linux contributors
 *
 * Infineon REAL3 IRS2381C ToF Zwetschge/PMDJGF calibration parser and
 * 9-phase / 5-phase calibrated depth demodulator.
 */

#pragma once

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <vector>

namespace libcamera {

struct TofIntrinsics {
	float fx = 167.96358f;
	float fy = 167.96358f;
	float cx = 114.96949f;
	float cy = 87.91890f;
	float k1 = 0.207316f;
	float k2 = -0.629454f;
	float p1 = -0.0007538f;
	float p2 = -0.0009207f;
	float k3 = 0.517092f;
};

struct TofFreqCalibration {
	uint32_t freqHz = 0;
	std::vector<float> fppn; /* 224 * 172 meters */
	std::array<float, 4> tempComp = { 0.0f, 0.0f, 0.0f, 0.0f };
	float offset = 0.0f;
	float wigglingOffset = 0.0f;
	std::vector<float> wigglingPhases;
	std::vector<float> wigglingAmps;
	std::vector<float> wigglingHarmonics;
	bool valid = false;
};

struct TofFrameResult {
	uint32_t subframes = 0;
	uint32_t validPixels = 0;
	uint32_t eyeSafetyError = 0;
	float roiMeanDepthMm = 0.0f;
	float temperatureC = 30.0f;
	bool temperatureMeasured = false;
	uint16_t frameNumber = 0;
};

struct TofDepthRoiSample {
	bool haveFreshFrame = false;
	bool valid = false;
	float depthMm = 0.0f;
	float medianMm = 0.0f;
	float iqrMm = 0.0f;
	uint32_t validPixels = 0;
	uint32_t roiPixels = 0;
};

class TofDemodulator
{
public:
	static constexpr uint32_t kWidth = 224;
	static constexpr uint32_t kHeight = 172;
	static constexpr uint32_t kSubframeRows = kHeight + 1;
	static constexpr uint32_t kRowBytesRaw12 = (kWidth * 3) / 2; /* 336 */
	static constexpr uint32_t kPixels = kWidth * kHeight;

	static constexpr double kSpeedOfLight = 299792458.0;
	static constexpr double kFreq1 = 80320000.0;
	static constexpr double kFreq2 = 60240000.0;
	static constexpr double kDMax1 = kSpeedOfLight / (2.0 * kFreq1);
	static constexpr double kDMax2 = kSpeedOfLight / (2.0 * kFreq2);
	static constexpr double kTwoPi = 6.28318530717958647692;

	/* LG LM-G820N IRS2381C NTC parameters (ModuleConfigCustom_IRS2381C_LGE). */
	static constexpr double kNtcRRef = 6800.0;
	static constexpr double kNtcR0 = 100000.0;
	static constexpr double kNtcTRefC = 25.0;
	static constexpr double kNtcBeta = 4200.0;

	TofDemodulator()
	{
		rebuildRayProjection();
	}

	bool loadCalibrationFromSysfs()
	{
		namespace fs = std::filesystem;
		std::vector<fs::path> candidates;

		std::error_code ec;
		const fs::path drvDir("/sys/bus/i2c/drivers/irs2381c");
		if (fs::exists(drvDir, ec)) {
			for (const auto &dev : fs::directory_iterator(drvDir, ec)) {
				const fs::path eeprom = dev.path() / "eeprom";
				if (fs::is_regular_file(eeprom, ec))
					candidates.push_back(eeprom);
				for (const auto &sub : fs::directory_iterator(dev.path(), ec)) {
					const fs::path nvm = sub.path() / "nvmem";
					if (fs::is_regular_file(nvm, ec))
						candidates.push_back(nvm);
				}
			}
		}

		const fs::path nvmemDir("/sys/bus/nvmem/devices");
		if (fs::exists(nvmemDir, ec)) {
			for (const auto &entry : fs::directory_iterator(nvmemDir, ec)) {
				if (entry.path().filename().string().find("2-003d") != std::string::npos) {
					const fs::path nvm = entry.path() / "nvmem";
					if (fs::is_regular_file(nvm, ec))
						candidates.push_back(nvm);
				}
			}
		}

		for (const auto &path : candidates) {
			int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
			if (fd < 0)
				continue;

			std::vector<uint8_t> data;
			uint8_t buf[16384];
			bool readOk = true;
			while (true) {
				ssize_t n = ::read(fd, buf, sizeof(buf));
				if (n > 0) {
					data.insert(data.end(), buf, buf + n);
				} else if (n == 0) {
					break;
				} else if (errno == EINTR) {
					continue;
				} else {
					readOk = false;
					break;
				}
			}
			::close(fd);

			if (readOk && loadCalibration(data.data(), data.size()))
				return true;
		}
		return false;
	}

	static TofDepthRoiSample sampleDepthRoi(const uint16_t *depthMm,
						int x0, int y0, int x1, int y1)
	{
		TofDepthRoiSample sample{};
		if (!depthMm)
			return sample;

		const int cx0 = std::clamp(x0, 0, static_cast<int>(kWidth));
		const int cy0 = std::clamp(y0, 0, static_cast<int>(kHeight));
		const int cx1 = std::clamp(x1, cx0, static_cast<int>(kWidth));
		const int cy1 = std::clamp(y1, cy0, static_cast<int>(kHeight));
		if (cx1 <= cx0 || cy1 <= cy0)
			return sample;

		sample.roiPixels = static_cast<uint32_t>((cx1 - cx0) * (cy1 - cy0));
		std::vector<uint16_t> vals;
		vals.reserve(sample.roiPixels);

		for (int y = cy0; y < cy1; ++y) {
			const uint16_t *row = depthMm + y * kWidth;
			for (int x = cx0; x < cx1; ++x) {
				const uint16_t z = row[x];
				if (z >= 100 && z <= 6500)
					vals.push_back(z);
			}
		}

		sample.validPixels = static_cast<uint32_t>(vals.size());
		if (sample.validPixels < 16 ||
		    sample.validPixels * 100 < sample.roiPixels * 15)
			return sample;

		std::sort(vals.begin(), vals.end());
		const size_t n = vals.size();
		const uint16_t q25 = vals[n / 4];
		const uint16_t q35 = vals[(n * 35) / 100];
		const uint16_t q50 = vals[n / 2];
		const uint16_t q75 = vals[(n * 3) / 4];

		sample.depthMm = static_cast<float>(q35);
		sample.medianMm = static_cast<float>(q50);
		sample.iqrMm = static_cast<float>(q75 - q25);
		sample.valid = true;
		return sample;
	}

	bool loadCalibration(const uint8_t *blob, size_t len)
	{
		if (!blob || len < 16)
			return false;

		const uint8_t *cal = nullptr;
		size_t calLen = 0;

		if (std::memcmp(blob, "PMDJGF", 6) == 0) {
			cal = blob;
			calLen = len;
		} else if (len >= 0x58 && std::memcmp(blob, "ZWETSCHGE", 9) == 0) {
			uint32_t tocCrc = getLe32(blob + 0x09);
			if (crc32(blob + 0x0d, 0x58 - 0x0d) != tocCrc)
				return false;

			uint32_t calAddr = getLe24(blob + 0x34);
			uint32_t calSize = getLe24(blob + 0x37);
			uint32_t calCrc = getLe32(blob + 0x3a);
			constexpr uint32_t kBase = 0x2000;
			if (calAddr < kBase || (calAddr - kBase) + calSize > len)
				return false;

			cal = blob + (calAddr - kBase);
			calLen = calSize;
			if (crc32(cal, calLen) != calCrc)
				return false;

			serial_.assign(reinterpret_cast<const char *>(blob + 0x45), 19);
			while (!serial_.empty() && serial_.back() == '\0')
				serial_.pop_back();
		} else {
			return false;
		}

		return parsePmdjgf(cal, calLen);
	}

	bool isCalibrated() const { return calibrated_; }
	const std::string &serial() const { return serial_; }
	const TofIntrinsics &intrinsics() const { return lens_; }

	TofFrameResult demodulate(const uint8_t *raw12, size_t rawSize,
				  uint16_t *outDepthMm,
				  uint8_t *outNv12Y, uint32_t nv12YStride,
				  uint8_t *outNv12UV, uint32_t nv12UVStride,
				  float minAmplitude = 1.5f)
	{
		TofFrameResult res{};
		if (!raw12 || rawSize < kRowBytesRaw12 * kSubframeRows * 5)
			return res;

		const uint32_t totalRows = static_cast<uint32_t>(rawSize / kRowBytesRaw12);
		const uint32_t totalBlocks = totalRows / kSubframeRows;
		if (totalBlocks < 5)
			return res;

		/* Detect valid subframe count (9 or 5) from PseudoData ROI fields. */
		uint32_t validBlocks = 0;
		std::array<uint16_t, kWidth> pseudo{};
		double tempSum = 0.0;
		unsigned int tempCount = 0;

		for (uint32_t b = 0; b < totalBlocks && b < 9; ++b) {
			unpackRow(raw12 + b * kSubframeRows * kRowBytesRaw12, pseudo.data());
			if (pseudo[24] != kWidth - 1 || pseudo[26] != kHeight - 1)
				break;
			if (pseudo[5] != b)
				return res;
			if (b == 0)
				res.frameNumber = pseudo[3];

			uint32_t eyeErr = (pseudo[42] & 0x0fffU) | ((pseudo[43] & 0x0f00U) << 8);
			if (eyeErr) {
				res.eyeSafetyError = eyeErr;
				return res;
			}

			double tC = 0.0;
			if (computeNtcTemp(pseudo[48] & 0x0fffU, pseudo[50] & 0x0fffU,
					   pseudo[47] & 0x0fffU, pseudo[49] & 0x0fffU, tC)) {
				tempSum += tC;
				tempCount++;
			}
			validBlocks++;
		}

		if (validBlocks != 9 && validBlocks != 5)
			return res;

		res.subframes = validBlocks;
		if (tempCount > 0) {
			res.temperatureC = static_cast<float>(tempSum / tempCount);
			res.temperatureMeasured = true;
		} else {
			res.temperatureC = 30.0f;
			res.temperatureMeasured = false;
		}

		const uint32_t numFreqs = (validBlocks - 1) / 4;
		/* Unpack modulated phase subframes (subframes 1..4, and 5..8 for 9-phase). */
		std::array<std::vector<uint16_t>, 8> phases;
		for (uint32_t s = 0; s < numFreqs * 4; ++s) {
			phases[s].resize(kPixels);
			const uint8_t *blkBase = raw12 + (s + 1) * kSubframeRows * kRowBytesRaw12;
			for (uint32_t y = 0; y < kHeight; ++y)
				unpackRow(blkBase + (y + 1) * kRowBytesRaw12,
					  phases[s].data() + y * kWidth);
		}

		const bool hasCal1 = freqCal1_.valid;
		const bool hasCal2 = freqCal2_.valid;
		const int cx = static_cast<int>(lens_.cx);
		const int cy = static_cast<int>(lens_.cy);
		double roiDepthSum = 0.0;
		uint32_t roiCount = 0;

		std::vector<uint16_t> depthBuf;
		if (!outDepthMm && (outNv12Y || outNv12UV))
			depthBuf.resize(kPixels, 0);
		uint16_t *depthPtr = outDepthMm ? outDepthMm : depthBuf.data();

		for (uint32_t y = 0; y < kHeight; ++y) {
			for (uint32_t x = 0; x < kWidth; ++x) {
				const uint32_t idx = y * kWidth + x;

				bool valid = !badMask_.empty() ? !badMask_[idx] : true;
				double distM = 0.0;

				const int s0 = phases[0][idx];
				const int s1 = phases[1][idx];
				const int s2 = phases[2][idx];
				const int s3 = phases[3][idx];
				if (s0 <= 10 || s0 >= 4090 || s1 <= 10 || s1 >= 4090 ||
				    s2 <= 10 || s2 >= 4090 || s3 <= 10 || s3 >= 4090)
					valid = false;

				const double i1 = static_cast<double>(s0 - s2);
				const double q1 = static_cast<double>(s3 - s1);
				const double amp1 = 0.5 * std::hypot(i1, q1);
				if (amp1 < minAmplitude)
					valid = false;

				if (valid) {
					double phi1 = std::atan2(q1, i1);
					if (phi1 < 0.0)
						phi1 += kTwoPi;
					const double d1 = applyFreqCal(phi1, idx, kFreq1, kDMax1,
								       hasCal1 ? &freqCal1_ : nullptr,
								       res.temperatureC);

					if (numFreqs == 2) {
						const int t0 = phases[4][idx];
						const int t1 = phases[5][idx];
						const int t2 = phases[6][idx];
						const int t3 = phases[7][idx];
						if (t0 <= 10 || t0 >= 4090 || t1 <= 10 || t1 >= 4090 ||
						    t2 <= 10 || t2 >= 4090 || t3 <= 10 || t3 >= 4090) {
							valid = false;
						} else {
							const double i2 = static_cast<double>(t0 - t2);
							const double q2 = static_cast<double>(t3 - t1);
							const double amp2 = 0.5 * std::hypot(i2, q2);
							if (amp2 < minAmplitude) {
								valid = false;
							} else {
								double phi2 = std::atan2(q2, i2);
								if (phi2 < 0.0)
									phi2 += kTwoPi;
								const double d2 = applyFreqCal(
									phi2, idx, kFreq2, kDMax2,
									hasCal2 ? &freqCal2_ : nullptr,
									res.temperatureC);

								double bestErr = 1e9;
								for (int k1 = 0; k1 < 4; ++k1) {
									const double c1 = d1 + k1 * kDMax1;
									for (int k2 = 0; k2 < 3; ++k2) {
										const double c2 = d2 + k2 * kDMax2;
										const double err = std::abs(c1 - c2);
										if (err < bestErr) {
											bestErr = err;
											distM = (4.0 * c1 + 3.0 * c2) / 7.0;
										}
									}
								}
							}
						}
					} else {
						distM = d1;
					}
				}

				uint16_t zMm = 0;
				if (valid) {
					const double z = distM * rayProjection_[idx] * 1000.0;
					if (z >= 1.0 && z <= 65535.0) {
						zMm = static_cast<uint16_t>(std::lround(z));
						res.validPixels++;
						if (std::abs(static_cast<int>(x) - cx) <= 10 &&
						    std::abs(static_cast<int>(y) - cy) <= 10) {
							roiDepthSum += z;
							roiCount++;
						}
					}
				}

				if (depthPtr)
					depthPtr[idx] = zMm;
			}
		}

		if (roiCount > 0)
			res.roiMeanDepthMm = static_cast<float>(roiDepthSum / roiCount);

		if (outNv12Y && outNv12UV && depthPtr)
			renderDepthNv12(depthPtr, outNv12Y, nv12YStride, outNv12UV, nv12UVStride);

		return res;
	}

	bool measureTemperature(const uint8_t *raw12, size_t rawSize, float &tempC) const
	{
		if (!raw12 || rawSize < kRowBytesRaw12)
			return false;

		std::array<uint16_t, kWidth> pseudo{};
		unpackRow(raw12, pseudo.data());
		if (pseudo[24] != kWidth - 1 || pseudo[26] != kHeight - 1)
			return false;

		double tC = 0.0;
		if (!computeNtcTemp(pseudo[48] & 0x0fffU, pseudo[50] & 0x0fffU,
				    pseudo[47] & 0x0fffU, pseudo[49] & 0x0fffU, tC))
			return false;

		tempC = static_cast<float>(tC);
		return true;
	}

private:
	static uint32_t getLe24(const uint8_t *p)
	{
		return static_cast<uint32_t>(p[0]) |
		       (static_cast<uint32_t>(p[1]) << 8) |
		       (static_cast<uint32_t>(p[2]) << 16);
	}

	static uint32_t getLe32(const uint8_t *p)
	{
		return static_cast<uint32_t>(p[0]) |
		       (static_cast<uint32_t>(p[1]) << 8) |
		       (static_cast<uint32_t>(p[2]) << 16) |
		       (static_cast<uint32_t>(p[3]) << 24);
	}

	static uint16_t getBe16(const uint8_t *p)
	{
		return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
	}

	static uint32_t getBe32(const uint8_t *p)
	{
		return (static_cast<uint32_t>(p[0]) << 24) |
		       (static_cast<uint32_t>(p[1]) << 16) |
		       (static_cast<uint32_t>(p[2]) << 8) |
		       static_cast<uint32_t>(p[3]);
	}

	static uint32_t crc32(const uint8_t *data, size_t len)
	{
		uint32_t crc = 0xffffffffU;
		for (size_t i = 0; i < len; ++i) {
			crc ^= data[i];
			for (int b = 0; b < 8; ++b)
				crc = (crc >> 1) ^ (0xedb88320U & -(crc & 1U));
		}
		return ~crc;
	}

	static float decodePmdF32(const uint8_t *p)
	{
		int32_t s = static_cast<int32_t>(getBe32(p));
		if (s == 0)
			return 0.0f;
		const float sign = s < 0 ? -1.0f : 1.0f;
		const uint32_t mag = s < 0 ? static_cast<uint32_t>(-static_cast<int64_t>(s))
					   : static_cast<uint32_t>(s);
		const uint32_t mant = (mag & 0x7fffffU) + (1U << 23);
		const int exp = static_cast<int>(mag >> 23) - 127;
		return sign * std::ldexp(static_cast<float>(mant) * (1.0f / 16777216.0f), exp);
	}

	static void unpackBitsLsb(const uint8_t *data, size_t nbytes,
				  uint32_t count, uint8_t bits,
				  std::vector<uint32_t> &out)
	{
		out.resize(count);
		const size_t nwords = nbytes / 4;
		const uint32_t mask = bits >= 32 ? 0xffffffffU : ((1U << bits) - 1U);
		uint64_t bitPos = 0;
		for (uint32_t i = 0; i < count; ++i) {
			const size_t wIdx = static_cast<size_t>(bitPos >> 5);
			const unsigned int bOff = static_cast<unsigned int>(bitPos & 31U);
			uint32_t val = (wIdx < nwords ? getBe32(data + wIdx * 4) : 0U) >> bOff;
			if (bOff + bits > 32 && (wIdx + 1) < nwords)
				val |= getBe32(data + (wIdx + 1) * 4) << (32 - bOff);
			out[i] = val & mask;
			bitPos += bits;
		}
	}

	static void unpackRow(const uint8_t *packed, uint16_t *out)
	{
		for (uint32_t x = 0; x < kWidth; x += 2) {
			const uint8_t b0 = packed[0];
			const uint8_t b1 = packed[1];
			const uint8_t b2 = packed[2];
			out[x] = static_cast<uint16_t>((b0 << 4) | (b2 & 0x0f));
			out[x + 1] = static_cast<uint16_t>((b1 << 4) | (b2 >> 4));
			packed += 3;
		}
	}

	static bool computeNtcTemp(uint32_t vRef1, uint32_t vNtc1,
				   uint32_t vRef2, uint32_t vNtc2, double &tempC)
	{
		const int dRef = static_cast<int>(vRef1) - static_cast<int>(vRef2);
		const int dNtc = static_cast<int>(vNtc1) - static_cast<int>(vNtc2);
		if (dNtc <= 0 || dRef <= dNtc)
			return false;
		const double ratio = (kNtcRRef / kNtcR0) /
				     (static_cast<double>(dRef) / static_cast<double>(dNtc) - 1.0);
		if (ratio <= 0.0)
			return false;
		const double invT = 1.0 / (kNtcTRefC + 273.15) + std::log(ratio) / kNtcBeta;
		tempC = 1.0 / invT - 273.15;
		return std::isfinite(tempC);
	}

	static double applyFreqCal(double phi, uint32_t px, double /*freqHz*/,
				   double dMax, const TofFreqCalibration *fc,
				   double tempC)
	{
		if (!fc || !fc->valid) {
			double d = std::fmod(phi, kTwoPi) * (dMax / kTwoPi);
			return d < 0.0 ? d + dMax : d;
		}

		double phiCorr = phi + fc->wigglingOffset;
		for (size_t k = 0; k < fc->wigglingAmps.size(); ++k) {
			if (fc->wigglingAmps[k] != 0.0f)
				phiCorr += fc->wigglingAmps[k] *
					   std::sin(phi * fc->wigglingHarmonics[k] +
						    fc->wigglingPhases[k]);
		}

		double d = phiCorr * (dMax / kTwoPi);
		const double dt = tempC - fc->tempComp[0];
		d -= ((fc->tempComp[3] * dt + fc->tempComp[2]) * dt + fc->tempComp[1]) * dt;
		d += fc->fppn[px] + fc->offset;
		d = std::fmod(d, dMax);
		if (d < 0.0)
			d += dMax;
		return d;
	}

	static void depthToYuv(uint16_t zMm, uint8_t &yOut, uint8_t &uOut, uint8_t &vOut)
	{
		if (zMm == 0) {
			yOut = 16;
			uOut = 128;
			vOut = 128;
			return;
		}
		/* Map 200 mm .. 4000 mm smoothly onto a high-contrast RGB gradient -> BT.601 YUV. */
		float t = std::clamp((static_cast<float>(zMm) - 200.0f) / 3800.0f, 0.0f, 1.0f);
		float r, g, b;
		if (t < 0.33f) {
			float s = t / 0.33f;
			r = 1.0f;
			g = s;
			b = 0.0f;
		} else if (t < 0.66f) {
			float s = (t - 0.33f) / 0.33f;
			r = 1.0f - s;
			g = 1.0f;
			b = s;
		} else {
			float s = (t - 0.66f) / 0.34f;
			r = 0.0f;
			g = 1.0f - s;
			b = 1.0f - 0.5f * s;
		}
		float R = r * 255.0f;
		float G = g * 255.0f;
		float B = b * 255.0f;
		yOut = static_cast<uint8_t>(std::clamp(16.0f + 0.257f * R + 0.504f * G + 0.098f * B, 16.0f, 235.0f));
		uOut = static_cast<uint8_t>(std::clamp(128.0f - 0.148f * R - 0.291f * G + 0.439f * B, 16.0f, 240.0f));
		vOut = static_cast<uint8_t>(std::clamp(128.0f + 0.439f * R - 0.368f * G - 0.071f * B, 16.0f, 240.0f));
	}

	static void renderDepthNv12(const uint16_t *depthMm,
				    uint8_t *yPlane, uint32_t yStride,
				    uint8_t *uvPlane, uint32_t uvStride)
	{
		for (uint32_t y = 0; y < kHeight; y += 2) {
			uint8_t *yRow0 = yPlane + y * yStride;
			uint8_t *yRow1 = yPlane + (y + 1) * yStride;
			uint8_t *uvRow = uvPlane + (y / 2) * uvStride;
			for (uint32_t x = 0; x < kWidth; x += 2) {
				uint8_t y00, u00, v00, y01, u01, v01;
				uint8_t y10, u10, v10, y11, u11, v11;
				depthToYuv(depthMm[y * kWidth + x], y00, u00, v00);
				depthToYuv(depthMm[y * kWidth + x + 1], y01, u01, v01);
				depthToYuv(depthMm[(y + 1) * kWidth + x], y10, u10, v10);
				depthToYuv(depthMm[(y + 1) * kWidth + x + 1], y11, u11, v11);
				yRow0[x] = y00;
				yRow0[x + 1] = y01;
				yRow1[x] = y10;
				yRow1[x + 1] = y11;
				uvRow[x] = static_cast<uint8_t>((u00 + u01 + u10 + u11) >> 2);
				uvRow[x + 1] = static_cast<uint8_t>((v00 + v01 + v10 + v11) >> 2);
			}
		}
	}

	void rebuildRayProjection()
	{
		rayProjection_.resize(kPixels);
		for (uint32_t y = 0; y < kHeight; ++y) {
			const double yd = (static_cast<double>(y) - lens_.cy) / lens_.fy;
			for (uint32_t x = 0; x < kWidth; ++x) {
				const double xd = (static_cast<double>(x) - lens_.cx) / lens_.fx;
				double ux = xd;
				double uy = yd;
				for (int it = 0; it < 12; ++it) {
					const double r2 = ux * ux + uy * uy;
					const double rad = 1.0 + r2 * (lens_.k1 + r2 * (lens_.k2 + r2 * lens_.k3));
					if (std::abs(rad) < 1e-12)
						break;
					const double xy = ux * uy;
					const double tx = 2.0 * lens_.p1 * xy + lens_.p2 * (r2 + 2.0 * ux * ux);
					const double ty = lens_.p1 * (r2 + 2.0 * uy * uy) + 2.0 * lens_.p2 * xy;
					ux = (xd - tx) / rad;
					uy = (yd - ty) / rad;
				}
				rayProjection_[y * kWidth + x] =
					static_cast<float>(1.0 / std::sqrt(1.0 + ux * ux + uy * uy));
			}
		}
	}

	bool parsePmdjgf(const uint8_t *cal, size_t len)
	{
		if (len < 15 || std::memcmp(cal, "PMDJGF", 6) != 0)
			return false;

		const uint16_t w = getBe16(cal + 7);
		const uint16_t h = getBe16(cal + 9);
		if (w != kWidth || h != kHeight)
			return false;

		std::array<TofFreqCalibration, 4> slots{};
		badMask_.assign(kPixels, 0);

		size_t pos = 0x0f;
		while (pos < len) {
			const uint8_t tag = cal[pos];
			if (tag == 0xff)
				break;
			if (tag == 0x80) {
				if (pos + 3 > len)
					break;
				const uint8_t cnt = cal[pos + 2];
				if (cnt == 36 && pos + 3 + cnt <= len) {
					float lf[9];
					std::memcpy(lf, cal + pos + 3, 36);
					lens_ = { lf[0], lf[1], lf[2], lf[3], lf[4], lf[5], lf[6], lf[7], lf[8] };
				}
				pos += 3 + cnt;
				continue;
			}
			if (pos + 3 > len)
				break;

			const uint8_t dtype = cal[pos + 1];
			const uint32_t cnt = cal[pos + 2] == 0 ? kPixels : cal[pos + 2];
			pos += 3;

			if (dtype == 0) {
				if (pos + cnt > len)
					break;
				if (tag == 0x06) {
					serial_.assign(reinterpret_cast<const char *>(cal + pos), cnt);
					while (!serial_.empty() && serial_.back() == '\0')
						serial_.pop_back();
				}
				pos += cnt;
			} else if (dtype == 1) {
				pos += static_cast<size_t>(cnt) * 2;
			} else if (dtype == 2 || dtype == 3) {
				const size_t nbytes = static_cast<size_t>(cnt) * 4;
				if (pos + nbytes > len)
					break;
				if (tag >= 0x10 && ((tag - 0x10) % 7) == 0) {
					const unsigned int slot = (tag - 0x10) / 7;
					if (slot < slots.size())
						slots[slot].freqHz = getBe32(cal + pos);
				}
				pos += nbytes;
			} else if (dtype == 4) {
				const size_t nbytes = static_cast<size_t>(cnt) * 4;
				if (pos + nbytes > len)
					break;
				std::vector<float> vals(cnt);
				for (uint32_t i = 0; i < cnt; ++i)
					vals[i] = decodePmdF32(cal + pos + i * 4);
				pos += nbytes;

				if (tag == 0x01 && cnt >= 9) {
					lens_ = { vals[0], vals[1], vals[2], vals[3],
						  vals[4], vals[5], vals[6], vals[7], vals[8] };
				} else if (tag >= 0x10) {
					const unsigned int slot = (tag - 0x10) / 7;
					const unsigned int sub = (tag - 0x10) % 7;
					if (slot < slots.size()) {
						if (sub == 2 && cnt >= 4) {
							slots[slot].tempComp = { vals[0], vals[1], vals[2], vals[3] };
						} else if (sub == 4 && cnt >= 1) {
							slots[slot].offset = vals[0];
						} else if (sub == 5 && cnt >= 4 && ((cnt - 1) % 3) == 0) {
							const size_t n = (cnt - 1) / 3;
							slots[slot].wigglingOffset = vals[0];
							slots[slot].wigglingPhases.assign(vals.begin() + 1, vals.begin() + 1 + n);
							slots[slot].wigglingAmps.assign(vals.begin() + 1 + n, vals.begin() + 1 + 2 * n);
							slots[slot].wigglingHarmonics.assign(vals.begin() + 1 + 2 * n, vals.begin() + 1 + 3 * n);
						}
					}
				}
			} else if (dtype == 5) {
				if (pos >= len)
					break;
				const uint8_t bits = cal[pos++];
				const size_t nbytes = ((static_cast<size_t>(cnt) * bits + 31) / 32) * 4;
				if (pos + nbytes > len)
					break;
				if (tag == 0x02 && cnt == kPixels) {
					std::vector<uint32_t> tmp;
					unpackBitsLsb(cal + pos, nbytes, kPixels, bits, tmp);
					for (uint32_t i = 0; i < kPixels; ++i)
						badMask_[i] = tmp[i] != 0 ? 1 : 0;
				}
				pos += nbytes;
			} else if (dtype == 6) {
				if (pos + 9 > len)
					break;
				const uint8_t bits = cal[pos++];
				const float scale = decodePmdF32(cal + pos);
				const float bias = decodePmdF32(cal + pos + 4);
				pos += 8;
				const size_t nbytes = ((static_cast<size_t>(cnt) * bits + 31) / 32) * 4;
				if (pos + nbytes > len)
					break;
				if (cnt == kPixels && tag >= 0x10 && ((tag - 0x10) % 7) == 1) {
					const unsigned int slot = (tag - 0x10) / 7;
					if (slot < slots.size()) {
						std::vector<uint32_t> tmp;
						unpackBitsLsb(cal + pos, nbytes, kPixels, bits, tmp);
						slots[slot].fppn.resize(kPixels);
						for (uint32_t i = 0; i < kPixels; ++i)
							slots[slot].fppn[i] = static_cast<float>(tmp[i]) * scale + bias;
						slots[slot].valid = true;
					}
				}
				pos += nbytes;
			} else {
				break;
			}
		}

		freqCal1_ = {};
		freqCal2_ = {};
		for (auto &slot : slots) {
			if (!slot.valid || slot.fppn.size() != kPixels)
				continue;
			if (slot.freqHz == static_cast<uint32_t>(kFreq1))
				freqCal1_ = std::move(slot);
			else if (slot.freqHz == static_cast<uint32_t>(kFreq2))
				freqCal2_ = std::move(slot);
		}

		rebuildRayProjection();
		calibrated_ = freqCal1_.valid;
		return calibrated_;
	}

	TofIntrinsics lens_{};
	std::string serial_;
	std::vector<uint8_t> badMask_;
	std::vector<float> rayProjection_;
	TofFreqCalibration freqCal1_{};
	TofFreqCalibration freqCal2_{};
	bool calibrated_ = false;
};

} /* namespace libcamera */
