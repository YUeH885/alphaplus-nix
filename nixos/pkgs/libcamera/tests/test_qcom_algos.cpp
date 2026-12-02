/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * Host unit tests for hardware-independent qcom pipeline algorithms.
 */

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

#include "awb_eeprom.h"
#include "fc4_state.h"
#include "flicker_detector.h"
#include "pdaf_engine.h"
#include "tof_demodulator.h"

namespace {

int g_failures = 0;

void check(bool cond, const char *expr, int line)
{
	if (!cond) {
		std::cerr << "FAIL line " << line << ": " << expr << "\n";
		++g_failures;
	}
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void packRaw12Row(const uint16_t *in, uint8_t *out, uint32_t width)
{
	for (uint32_t x = 0; x < width; x += 2) {
		const uint16_t p0 = in[x] & 0x0fffU;
		const uint16_t p1 = in[x + 1] & 0x0fffU;
		out[0] = static_cast<uint8_t>(p0 >> 4);
		out[1] = static_cast<uint8_t>(p1 >> 4);
		out[2] = static_cast<uint8_t>((p0 & 0x0fU) | ((p1 & 0x0fU) << 4));
		out += 3;
	}
}

void writeBe16(uint8_t *dst, uint16_t value)
{
	dst[0] = static_cast<uint8_t>(value >> 8);
	dst[1] = static_cast<uint8_t>(value & 0xffU);
}

void testAwbEeprom()
{
	std::array<uint8_t, 8> block{};
	auto putLe16 = [&](std::size_t off, uint16_t val) {
		block[off] = static_cast<uint8_t>(val & 0xffU);
		block[off + 1] = static_cast<uint8_t>(val >> 8);
	};

	putLe16(0, 512);  /* 0.5 */
	putLe16(2, 1024); /* 1.0 */
	putLe16(4, 768);  /* 0.75 */
	uint16_t sum = 0;
	for (std::size_t i = 0; i < 6; ++i)
		sum += block[i];
	putLe16(6, sum);

	auto parsed = libcamera::qcom::awbEepromRatios(block);
	CHECK(parsed.has_value());
	CHECK(std::abs((*parsed)[0] - 0.5f) < 1e-5f);
	CHECK(std::abs((*parsed)[1] - 1.0f) < 1e-5f);
	CHECK(std::abs((*parsed)[2] - 0.75f) < 1e-5f);

	block[6] ^= 0x01;
	CHECK(!libcamera::qcom::awbEepromRatios(block).has_value());

	std::array<uint8_t, 8> zeros{};
	CHECK(!libcamera::qcom::awbEepromRatios(zeros).has_value());
}

void testPdafCalibration()
{
	using libcamera::qcom::PdafCalibration;
	std::array<uint8_t, PdafCalibration::kEepromBlockBytes> block{};

	writeBe16(&block[0], 4);
	writeBe16(&block[2], PdafCalibration::kGainW);
	writeBe16(&block[4], PdafCalibration::kGainH);

	std::size_t off = 6;
	for (unsigned int i = 0; i < PdafCalibration::kGainPoints; ++i, off += 2)
		writeBe16(&block[off], 256); /* 1.0 */
	for (unsigned int i = 0; i < PdafCalibration::kGainPoints; ++i, off += 2)
		writeBe16(&block[off], 512); /* 2.0 */

	writeBe16(&block[off], 4); /* qShift = 4 -> scale = 16 */
	writeBe16(&block[off + 2], PdafCalibration::kDccW);
	writeBe16(&block[off + 4], PdafCalibration::kDccH);
	off += 6;
	for (unsigned int i = 0; i < PdafCalibration::kDccPoints; ++i, off += 2)
		writeBe16(&block[off], 160); /* 10.0 */

	uint32_t sum = 0;
	for (std::size_t i = 0; i < PdafCalibration::kEepromPayloadBytes; ++i)
		sum += block[i];
	writeBe16(&block[PdafCalibration::kEepromPayloadBytes], static_cast<uint16_t>(sum & 0xffffU));

	auto cal = PdafCalibration::parseEepromBlock(block);
	CHECK(cal.has_value());
	CHECK(cal->qShift() == 4);
	CHECK(std::abs(cal->sampleGainL(0.5, 0.5) - 1.0f) < 1e-4f);
	CHECK(std::abs(cal->sampleGainR(0.5, 0.5) - 2.0f) < 1e-4f);
	CHECK(std::abs(cal->sampleDcc(0.5, 0.5) - 10.0) < 1e-4);

	/* Corrupt checksum. */
	auto badChecksum = block;
	badChecksum[PdafCalibration::kEepromPayloadBytes] ^= 0xff;
	CHECK(!PdafCalibration::parseEepromBlock(badChecksum).has_value());

	/* Invalid header version with valid checksum. */
	auto badVer = block;
	writeBe16(&badVer[0], 3);
	uint32_t badSum = 0;
	for (std::size_t i = 0; i < PdafCalibration::kEepromPayloadBytes; ++i)
		badSum += badVer[i];
	writeBe16(&badVer[PdafCalibration::kEepromPayloadBytes], static_cast<uint16_t>(badSum & 0xffffU));
	CHECK(!PdafCalibration::parseEepromBlock(badVer).has_value());
}

void testFc4State()
{
	using namespace libcamera::qcom;

	const auto golden = getGoldenRefs(17);
	const std::array<RgbRatio, 2> calib = {{
		{ golden[0].r * 1.1f, golden[0].b * 0.9f },
		{ golden[1].r * 1.1f, golden[1].b * 0.9f },
	}};

	float scR = 0.0f, scB = 0.0f;
	float invScR = 0.0f, invScB = 0.0f;
	goldenToCalRbRatio(0.6f, 0.45f, golden, calib, scR, scB);
	calRbRatio(0.6f * scR, 0.45f * scB, golden, calib, invScR, invScB);
	CHECK(std::abs(scR * invScR - 1.0f) < 1e-4f);
	CHECK(std::abs(scB * invScB - 1.0f) < 1e-4f);

	FC4IqmState st;
	st.reset();
	CHECK(st.state == FC4IqmState::State::Uninitialized);
	CHECK(!st.canProcessInput(1'000'000'000ULL, 1, 50.0f, 50.0f));

	st.state = FC4IqmState::State::Ready;
	/* Unstable scene with large luma error must be gated. */
	CHECK(!st.canProcessInput(1'000'000'000ULL, 0, 60.0f, 50.0f));
	CHECK(st.canProcessInput(1'000'000'000ULL, 0, 52.0f, 50.0f));

	st.submitInput(1'000'000'000ULL, 1);
	CHECK(st.state == FC4IqmState::State::InputSubmitted);
	CHECK(!st.getOutput());

	st.submitInference({ 0.7f, 0.4f, 0.6f, 0.0f, 0.25f, 0.5f, 0.75f });
	CHECK(st.state == FC4IqmState::State::OutputReady);
	CHECK(st.getOutput(5, 0.42f, 17));
	CHECK(st.state == FC4IqmState::State::Ready);
	CHECK(st.updateCount == 1);
	/* Class 5 is shifted by +10 -> 150000.42 */
	CHECK(std::abs(st.historySlots[3] - 150000.42f) < 1e-2f);

	/* Rate limiting within kMinIntervalNs. */
	CHECK(!st.canProcessInput(1'050'000'000ULL, 1, 50.0f, 50.0f));
	CHECK(st.canProcessInput(1'150'000'000ULL, 1, 50.0f, 50.0f));
}

void testFlickerDetector()
{
	using libcamera::qcom::FlickerDetector;

	FlickerDetector det;
	CHECK(det.detectedPeriod() == 0);
	CHECK(det.update(nullptr, 1000, 1000.0, 1000.0) == 0);

	constexpr double kRowDurationNs = 500000.0; /* 24 ms total readout across 48 rows */
	constexpr double kFrameIntervalNs = 33333333.0; /* 30 fps */
	constexpr double kExposureNs = 4000000.0; /* 4 ms: non-integer multiple of 8.33/10 ms */

	auto runSynthetic = [&](double flickerFreqHz) -> int32_t {
		det.reset();
		std::vector<uint32_t> bg(FlickerDetector::kCols * FlickerDetector::kRows *
					 FlickerDetector::kRegionWords,
					 0);
		int32_t result = 0;
		for (unsigned int f = 0; f < 40; ++f) {
			const uint64_t tsNs = 1'000'000'000ULL +
					      static_cast<uint64_t>(f * kFrameIntervalNs);
			for (unsigned int r = 0; r < FlickerDetector::kRows; ++r) {
				const double tSec = (static_cast<double>(tsNs) + r * kRowDurationNs) * 1e-9;
				const double luma = 128.0 * (1.0 + 0.25 * std::sin(2.0 * M_PI * flickerFreqHz * tSec));
				const uint32_t sum = static_cast<uint32_t>(std::lround(luma * 100.0));
				for (unsigned int c = 0; c < FlickerDetector::kCols; ++c) {
					uint32_t *cell = &bg[(r * FlickerDetector::kCols + c) *
							     FlickerDetector::kRegionWords];
					cell[0] = sum;
					cell[1] = sum;
					cell[2] = sum;
					cell[3] = sum;
					cell[4] = 100;
					cell[5] = 100;
					cell[6] = 100;
					cell[7] = 100;
				}
			}
			result = det.update(bg.data(), tsNs, kRowDurationNs, kExposureNs);
		}
		return result;
	};

	CHECK(runSynthetic(100.0) == FlickerDetector::kPeriod50HzUs);
	CHECK(runSynthetic(120.0) == FlickerDetector::kPeriod60HzUs);
	det.reset();
	CHECK(det.detectedPeriod() == 0);
}

void testTofDemodulator()
{
	using libcamera::TofDemodulator;

	TofDemodulator demod;

	/* Invalid / truncated input must return 0 subframes and fail temperature check. */
	std::vector<uint8_t> smallBuf(16, 0);
	float tempC = 0.0f;
	CHECK(!demod.measureTemperature(smallBuf.data(), smallBuf.size(), tempC));
	auto emptyRes = demod.demodulate(smallBuf.data(), smallBuf.size(),
					 nullptr, nullptr, 0, nullptr, 0, 10.0f);
	CHECK(emptyRes.subframes == 0);
	CHECK(emptyRes.validPixels == 0);

	/* Build a valid 5-phase raw12 frame targeting phase = pi/2 (~0.467 m at 80.32 MHz). */
	const size_t subframeBytes = TofDemodulator::kSubframeRows * TofDemodulator::kRowBytesRaw12;
	std::vector<uint8_t> raw(5 * subframeBytes, 0);
	std::array<uint16_t, TofDemodulator::kWidth> pseudoRow{};
	pseudoRow[3] = 1; /* frame number */
	pseudoRow[24] = TofDemodulator::kWidth - 1;
	pseudoRow[26] = TofDemodulator::kHeight - 1;
	/* NTC values that yield ratio = 1.0 -> tempC = 25 C (dRef = 1068, dNtc = 1000). */
	pseudoRow[47] = 100;  /* vRef2 */
	pseudoRow[48] = 1168; /* vRef1 -> dRef = 1068 */
	pseudoRow[49] = 100;  /* vNtc2 */
	pseudoRow[50] = 1100; /* vNtc1 -> dNtc = 1000 */

	const std::array<uint16_t, 5> phaseVals = { 1000, 1500, 1000, 1500, 2500 };
	/* Subframes 1..4: s0=1500, s1=1000, s2=1500, s3=2500 -> i=0, q=1500 -> phi = pi/2 */
	for (uint32_t s = 0; s < 5; ++s) {
		pseudoRow[5] = static_cast<uint16_t>(s);
		uint8_t *blk = raw.data() + s * subframeBytes;
		packRaw12Row(pseudoRow.data(), blk, TofDemodulator::kWidth);
		std::array<uint16_t, TofDemodulator::kWidth> pixRow{};
		pixRow.fill(phaseVals[s]);
		for (uint32_t y = 0; y < TofDemodulator::kHeight; ++y)
			packRaw12Row(pixRow.data(),
				     blk + (y + 1) * TofDemodulator::kRowBytesRaw12,
				     TofDemodulator::kWidth);
	}

	CHECK(demod.measureTemperature(raw.data(), raw.size(), tempC));
	CHECK(tempC > 20.0f && tempC < 30.0f);

	std::vector<uint16_t> depthMm(TofDemodulator::kPixels, 0);
	auto res = demod.demodulate(raw.data(), raw.size(), depthMm.data(),
				    nullptr, 0, nullptr, 0, 10.0f);
	CHECK(res.subframes == 5);
	CHECK(res.validPixels == TofDemodulator::kPixels);
	CHECK(res.temperatureMeasured);
	/* At optical center (cx, cy), rayProjection ~ 1.0, depth ~ (dMax1 / 4) * 1000 ~ 466 mm. */
	const float expectedMm = static_cast<float>((TofDemodulator::kDMax1 * 0.25) * 1000.0);
	CHECK(std::abs(res.roiMeanDepthMm - expectedMm) < 15.0f);
}

} /* namespace */

int main()
{
	testAwbEeprom();
	testPdafCalibration();
	testFc4State();
	testFlickerDetector();
	testTofDemodulator();

	if (g_failures != 0) {
		std::cerr << g_failures << " test assertion(s) failed\n";
		return 1;
	}
	std::cout << "All qcom pipeline algorithm unit tests passed\n";
	return 0;
}
