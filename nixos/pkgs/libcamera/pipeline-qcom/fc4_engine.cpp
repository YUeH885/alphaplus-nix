/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include "fc4_engine.h"
#include "fc4_postprocess.h"
#include "fc4_state.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#include <onnxruntime_cxx_api.h>
#pragma GCC diagnostic pop

#include <libcamera/base/log.h>

namespace libcamera {
LOG_DECLARE_CATEGORY(QcomPipeline)
}

namespace libcamera::qcom {

namespace {

constexpr float kHighLumaClip = 0.8834999799728394f;

void preprocessGrid(const std::array<std::array<float, 3>, 3072> &bgRgb,
		    const std::array<RgbRatio, 2> &goldenRefs,
		    const std::array<RgbRatio, 2> &calibRefs,
		    std::vector<float> &out)
{
	out.assign(3072 * 3, 0.0f);
	for (size_t i = 0; i < 3072; ++i) {
		const float rNorm = bgRgb[i][0] / 255.0f;
		const float gNorm = bgRgb[i][1] / 255.0f;
		const float bNorm = bgRgb[i][2] / 255.0f;
		if (gNorm <= 0.0f)
			continue;

		const float rRatio = rNorm / gNorm;
		const float bRatio = bNorm / gNorm;
		float scaleR = 1.0f;
		float scaleB = 1.0f;
		calRbRatio(rRatio, bRatio, goldenRefs, calibRefs, scaleR, scaleB);

		const float rScaled = rNorm * scaleR;
		const float bScaled = bNorm * scaleB;
		if (rScaled > kHighLumaClip || gNorm > kHighLumaClip || bScaled > kHighLumaClip)
			continue;

		out[i * 3 + 0] = std::clamp(rScaled, 0.0f, 1.0f);
		out[i * 3 + 1] = std::clamp(gNorm, 0.0f, 1.0f);
		out[i * 3 + 2] = std::clamp(bScaled, 0.0f, 1.0f);
	}
}

} /* namespace */

struct FC4Engine::Impl {
	static constexpr size_t kNumSensors = 3;

	static size_t sensorSlot(const std::string &sensorName)
	{
		if (sensorName == "imx351")
			return 0;
		if (sensorName == "s5k3m5")
			return 2;
		return 1;
	}

	bool available_ = false;
	bool running_{ false };
	std::array<uint64_t, kNumSensors> activeGeneration_{ 1, 1, 1 };

	std::unique_ptr<Ort::Env> env_;
	std::unique_ptr<Ort::Session> fc4Session_;
	std::array<std::unique_ptr<Ort::Session>, kNumSensors> classifierSessions_;
	Ort::MemoryInfo memoryInfo_{ nullptr };

	struct PendingResult {
		uint64_t generation = 0;
		std::string sensorName;
		uint32_t statsSequence = 0;
		uint64_t timestampNs = 0;
		int finalClass = 0;
		float finalWeight = 0.0f;
		int sensorType = 17;
		float estR = 0.0f;
		float estB = 0.0f;
		int topClass1 = 0;
		float topConf1 = 0.0f;
		float durationMs = 0.0f;
		std::array<float, 4> classProbabilities{};
		LgAwbWhiteBalanceCalibration calibration{};
	};

	std::thread workerThread_;
	mutable std::mutex mutex_;
	std::condition_variable cv_;
	std::array<std::optional<FC4Snapshot>, kNumSensors> pendingSnapshot_{};
	std::array<std::optional<PendingResult>, kNumSensors> pendingResult_{};
	size_t nextSlot_ = 0;
	std::array<FC4IqmState, kNumSensors> sensorStates_{};
	std::array<std::optional<FC4PostprocessOutput>, kNumSensors> lastPostOut_{};

	explicit Impl(const std::string &modelDir)
	{
		for (auto &s : sensorStates_) {
			s.reset();
			s.state = FC4IqmState::State::Ready;
		}
		try {
			env_ = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "lg_awb_dnn");
			Ort::SessionOptions opts;
			opts.SetIntraOpNumThreads(4);

			std::string fc4Path = modelDir + "/fc4_awb.onnx";
			fc4Session_ = std::make_unique<Ort::Session>(*env_, fc4Path.c_str(), opts);

			std::string clsPaths[3] = {
				modelDir + "/wb_graph_imx351w.onnx",
				modelDir + "/wb_graph_imx363.onnx",
				modelDir + "/wb_graph_s5k3m5t.onnx"
			};
			for (size_t i = 0; i < 3; ++i) {
				classifierSessions_[i] = std::make_unique<Ort::Session>(*env_, clsPaths[i].c_str(), opts);
			}

			memoryInfo_ = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
			available_ = true;
			running_ = true;
			workerThread_ = std::thread(&Impl::workerLoop, this);
			LOG(QcomPipeline, Info) << "FC4Engine initialized with models in " << modelDir;
		} catch (const std::exception &e) {
			LOG(QcomPipeline, Error) << "FC4Engine initialization failed: " << e.what();
			available_ = false;
		}
	}

	~Impl()
	{
		{
			std::lock_guard<std::mutex> lock(mutex_);
			running_ = false;
		}
		cv_.notify_all();
		if (workerThread_.joinable())
			workerThread_.join();
	}

	void reset(const std::string &sensorName, uint64_t generation)
	{
		const size_t idx = sensorSlot(sensorName);
		std::lock_guard<std::mutex> lock(mutex_);
		activeGeneration_[idx] = generation;
		pendingSnapshot_[idx].reset();
		pendingResult_[idx].reset();
		sensorStates_[idx].reset();
		sensorStates_[idx].state = FC4IqmState::State::Ready;
		lastPostOut_[idx].reset();
	}

	bool submitSnapshot(FC4Snapshot &&snapshot)
	{
		if (!available_)
			return false;

		const size_t stateIdx = sensorSlot(snapshot.sensorName);

		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!running_ || snapshot.generation != activeGeneration_[stateIdx])
				return false;

			if (pendingSnapshot_[stateIdx].has_value())
				return false;

			auto &sState = sensorStates_[stateIdx];
			if (!sState.initialized) {
				sState.reset();
				sState.state = FC4IqmState::State::Ready;
			}

			if (!sState.canProcessInput(snapshot.timestampNs, snapshot.stableCount,
						    snapshot.currentLuma, snapshot.targetLuma))
				return false;

			sState.submitInput(snapshot.timestampNs, snapshot.stableCount);
			pendingSnapshot_[stateIdx].emplace(std::move(snapshot));
		}
		cv_.notify_one();
		return true;
	}

	bool hasResult(const std::string &sensorName, uint64_t currentGeneration) const
	{
		const size_t idx = sensorSlot(sensorName);
		std::lock_guard<std::mutex> lock(mutex_);
		return pendingResult_[idx].has_value() &&
		       pendingResult_[idx]->generation == currentGeneration &&
		       pendingResult_[idx]->sensorName == sensorName;
	}

	std::optional<FC4Result> popResult(const std::string &sensorName, uint64_t currentGeneration)
	{
		const size_t stateIdx = sensorSlot(sensorName);
		std::lock_guard<std::mutex> lock(mutex_);
		auto &slotResult = pendingResult_[stateIdx];
		if (!slotResult)
			return std::nullopt;
		if (slotResult->generation != currentGeneration || slotResult->sensorName != sensorName) {
			slotResult.reset();
			return std::nullopt;
		}

		auto &sState = sensorStates_[stateIdx];
		if (!sState.getOutput(slotResult->finalClass, slotResult->finalWeight, slotResult->sensorType))
			return std::nullopt;

		auto calibRefs = resolveCalibRefs(slotResult->calibration, slotResult->sensorType);

		FC4Result result;
		result.generation = slotResult->generation;
		result.sensorName = slotResult->sensorName;
		result.statsSequence = slotResult->statsSequence;
		result.timestampNs = slotResult->timestampNs;
		result.iqmTuple = sState.getIqmTuple(goldenImx363, calibRefs);
		result.classProbabilities = slotResult->classProbabilities;
		result.metadata = sState.extractMetadata(goldenImx363, calibRefs);
		result.filteredOutdoorProb = sState.historySlots[4];
		result.estR = slotResult->estR;
		result.estB = slotResult->estB;
		result.topClass1 = slotResult->topClass1;
		result.topConf1 = slotResult->topConf1;
		result.finalClass = slotResult->finalClass;
		result.durationMs = slotResult->durationMs;

		slotResult.reset();
		return result;
	}

	void markReadyOnFailure(size_t stateIdx, uint64_t generation)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (running_ && generation == activeGeneration_[stateIdx])
			sensorStates_[stateIdx].state = FC4IqmState::State::Ready;
	}

	void workerLoop()
	{
		while (true) {
			FC4Snapshot snapshot;
			bool skipFc4 = false;
			std::optional<FC4PostprocessOutput> cachedPost;
			size_t stateIdx = 0;
			{
				std::unique_lock<std::mutex> lock(mutex_);
				cv_.wait(lock, [this]() {
					if (!running_)
						return true;
					for (const auto &slot : pendingSnapshot_)
						if (slot.has_value())
							return true;
					return false;
				});
				if (!running_)
					break;

				bool found = false;
				for (size_t offset = 0; offset < kNumSensors; ++offset) {
					const size_t idx = (nextSlot_ + offset) % kNumSensors;
					if (pendingSnapshot_[idx].has_value()) {
						stateIdx = idx;
						nextSlot_ = (idx + 1) % kNumSensors;
						snapshot = std::move(*pendingSnapshot_[idx]);
						pendingSnapshot_[idx].reset();
						found = true;
						break;
					}
				}
				if (!found || snapshot.generation != activeGeneration_[stateIdx])
					continue;

				auto &sState = sensorStates_[stateIdx];
				sState.state = FC4IqmState::State::Processing;

				if (snapshot.stableCount > 30 && lastPostOut_[stateIdx].has_value()) {
					skipFc4 = true;
					cachedPost = lastPostOut_[stateIdx];
				}
			}

			try {
				runInferenceAndCorrection(snapshot, skipFc4, cachedPost, stateIdx);
			} catch (const std::exception &e) {
				LOG(QcomPipeline, Error)
					<< "FC4Engine inference failed for " << snapshot.sensorName
					<< ": " << e.what();
				markReadyOnFailure(stateIdx, snapshot.generation);
			}
		}
	}

	void runInferenceAndCorrection(const FC4Snapshot &snapshot, bool skipFc4,
				       const std::optional<FC4PostprocessOutput> &cachedPost, size_t stateIdx)
	{
		auto t0 = std::chrono::high_resolution_clock::now();
		int sensorType = 17;
		if (snapshot.sensorName == "imx351")
			sensorType = 16;
		else if (snapshot.sensorName == "s5k3m5")
			sensorType = 18;

		auto goldenRefs = getGoldenRefs(sensorType);
		auto calibRefs = resolveCalibRefs(snapshot.calibration, sensorType);

		/* 1. Preprocess and run classifier model (sensor golden domain) */
		std::vector<float> clsData;
		preprocessGrid(snapshot.bgRgb, goldenRefs, calibRefs, clsData);

		std::array<int64_t, 3> clsShape = { 1, 3072, 3 };
		Ort::Value clsTensor = Ort::Value::CreateTensor<float>(
			memoryInfo_, clsData.data(), clsData.size(), clsShape.data(), clsShape.size());
		const char *clsInNames[] = { "input/rgb_stat:0" };
		const char *clsOutNames[] = { "probabilities" };
		auto clsOut = classifierSessions_[stateIdx]->Run(
			Ort::RunOptions{ nullptr }, clsInNames, &clsTensor, 1, clsOutNames, 1);
		float *probs = clsOut[0].GetTensorMutableData<float>();

		for (int i = 0; i < 4; ++i) {
			if (!std::isfinite(probs[i])) {
				markReadyOnFailure(stateIdx, snapshot.generation);
				return;
			}
		}

		FC4PostprocessOutput postOut;
		if (skipFc4 && cachedPost.has_value()) {
			postOut = *cachedPost;
		} else {
			/* 2. Preprocess and run FC4 model (IMX363 golden domain) */
			std::vector<float> fc4Data;
			preprocessGrid(snapshot.bgRgb, goldenImx363, calibRefs, fc4Data);

			std::array<int64_t, 4> fc4Shape = { 1, 48, 64, 3 };
			Ort::Value fc4Tensor = Ort::Value::CreateTensor<float>(
				memoryInfo_, fc4Data.data(), fc4Data.size(), fc4Shape.data(), fc4Shape.size());
			const char *fc4InNames[] = { "X:0" };
			const char *fc4OutNames[] = { "to1dim/concat_rgb_classes:0" };
			auto fc4Out = fc4Session_->Run(
				Ort::RunOptions{ nullptr }, fc4InNames, &fc4Tensor, 1, fc4OutNames, 1);
			float *raw7 = fc4Out[0].GetTensorMutableData<float>();

			for (int i = 0; i < 7; ++i) {
				if (!std::isfinite(raw7[i])) {
					markReadyOnFailure(stateIdx, snapshot.generation);
					return;
				}
			}
			if (raw7[1] <= 1e-6f || raw7[0] <= 0.0f || raw7[2] <= 0.0f) {
				markReadyOnFailure(stateIdx, snapshot.generation);
				return;
			}

			postOut = fc4Postprocess(fc4Data.data(), raw7, sensorType, snapshot.luxIndex);
		}

		/* 3. Assemble 7 slots in golden domain for AEC history state transition */
		float goldenGainR = postOut.corrR > 1e-6f ? 1.0f / postOut.corrR : 1.0f;
		float goldenGainB = postOut.corrB > 1e-6f ? 1.0f / postOut.corrB : 1.0f;
		std::array<float, 7> newSlots = {
			goldenGainR,
			1.0f,
			goldenGainB,
			0.0f,
			probs[1],
			probs[2],
			probs[3]
		};

		auto t1 = std::chrono::high_resolution_clock::now();
		double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!running_ || snapshot.generation != activeGeneration_[stateIdx])
				return;

			auto &sState = sensorStates_[stateIdx];
			if (!sState.initialized)
				sState.reset();

			if (!skipFc4)
				lastPostOut_[stateIdx] = postOut;

			sState.submitInference(newSlots);

			PendingResult pending;
			pending.generation = snapshot.generation;
			pending.sensorName = snapshot.sensorName;
			pending.statsSequence = snapshot.statsSequence;
			pending.timestampNs = snapshot.timestampNs;
			pending.finalClass = postOut.finalClass;
			pending.finalWeight = postOut.finalWeight;
			pending.sensorType = sensorType;
			pending.estR = postOut.fc4EstR;
			pending.estB = postOut.fc4EstB;
			pending.topClass1 = postOut.topClass1;
			pending.topConf1 = postOut.topConf1;
			pending.durationMs = static_cast<float>(ms);
			pending.classProbabilities = { probs[0], probs[1], probs[2], probs[3] };
			pending.calibration = snapshot.calibration;

			pendingResult_[stateIdx] = std::move(pending);
		}
	}
};

FC4Engine::FC4Engine(const std::string &modelDir)
	: impl_(std::make_unique<Impl>(modelDir))
{
}

FC4Engine::~FC4Engine() = default;

bool FC4Engine::isAvailable() const
{
	return impl_ && impl_->available_;
}

void FC4Engine::reset(const std::string &sensorName, uint64_t generation)
{
	if (impl_)
		impl_->reset(sensorName, generation);
}

bool FC4Engine::submitSnapshot(FC4Snapshot &&snapshot)
{
	if (impl_)
		return impl_->submitSnapshot(std::move(snapshot));
	return false;
}

bool FC4Engine::hasResult(const std::string &sensorName, uint64_t currentGeneration) const
{
	if (!impl_)
		return false;
	return impl_->hasResult(sensorName, currentGeneration);
}

std::optional<FC4Result> FC4Engine::popResult(const std::string &sensorName, uint64_t currentGeneration)
{
	if (!impl_)
		return std::nullopt;
	return impl_->popResult(sensorName, currentGeneration);
}

} /* namespace libcamera::qcom */
