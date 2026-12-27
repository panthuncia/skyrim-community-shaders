#include "Profiler.h"
#include "Utils/Switches.h"

#include <algorithm>
#include <span>
#include <unordered_map>

float Profiler::RollingHistory::GetAverage() const
{
	if (count == 0)
		return lastMs;
	float sum = 0.0f;
	for (uint32_t i = 0; i < count; i++)
		sum += history[i];
	return sum / static_cast<float>(count);
}

float Profiler::RollingHistory::GetPercentile(float p) const
{
	if (count == 0)
		return lastMs;

	if (sortedDirty) {
		std::copy_n(history, count, sorted.begin());
		std::sort(sorted.begin(), sorted.begin() + count);
		sortedDirty = false;
	}

	float idx = (p / 100.0f) * static_cast<float>(count - 1);
	uint32_t lo = static_cast<uint32_t>(idx);
	uint32_t hi = std::min(lo + 1, count - 1);
	float frac = idx - static_cast<float>(lo);
	return sorted[lo] * (1.0f - frac) + sorted[hi] * frac;
}

void Profiler::Initialize()
{
	Release();
	initialized = true;
}

void Profiler::Release()
{
	skipped = {};
	results.clear();
	knownTimers.clear();
	knownTimerIndex.clear();
	collectedFrames = 0;
	totalTimeMs = 0.0f;
	initialized = false;
	frameActive = false;
	frameClosed = false;
}

void Profiler::BeginFrame()
{
	if (!initialized || frameActive || !IsActive())
		return;

	CollectResults();
	frameActive = true;
}

void Profiler::MarkPassSkipped(std::string_view name)
{
	if (initialized && frameActive && IsActive())
		skipped.Add(name);
}

void Profiler::SkipMarks::Add(std::string_view name)
{
	const auto live = std::span(names).first(count);
	if (std::ranges::find(live, name) != live.end())
		return;
	if (count < names.size())
		names[count].assign(name);
	else
		names.emplace_back(name);
	count++;
}

void Profiler::PushSkipSamples()
{
	for (const auto& name : std::span(skipped.names).first(skipped.count)) {
		auto it = knownTimerIndex.find(name);
		// A render graph pass's samples arrive late and in bursts, so one still waiting means it ran.
		if (it == knownTimerIndex.end() || ExternalPending(name))
			continue;
		// lastSampleFrame stays, so a pass that is always skipped still retires.
		knownTimers[it->second].gpu.PushSample(0.0f);
	}
	skipped.count = 0;
}

bool Profiler::ExternalPending(const std::string& a_name) const
{
	return std::ranges::any_of(pendingExternal, [&](const auto& a_frame) { return a_frame.second.contains(a_name); });
}

void Profiler::AddExternalSample(std::string_view a_name, float a_gpuMs, uint64_t a_frame)
{
	// Nothing collects the samples while timing is off.
	if (!initialized || !IsActive())
		return;
	pendingExternal[a_frame][std::string(a_name)] += a_gpuMs;
}

void Profiler::EndFrame()
{
	// Before the early return, so it is kept while timing is off.
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	if (lastFrameTicks != 0)
		frameHistory.PushSample(static_cast<float>(static_cast<double>(now.QuadPart - lastFrameTicks) * ticksToMs));
	lastFrameTicks = now.QuadPart;

	if (!initialized)
		return;

	frameCounter.fetch_add(1, std::memory_order_relaxed);
	if (std::exchange(frameActive, false))
		frameClosed = true;
	BeginFrame();
}

Profiler::KnownTimer& Profiler::Known(const std::string& a_name)
{
	auto [it, inserted] = knownTimerIndex.try_emplace(a_name, knownTimers.size());
	if (inserted) {
		KnownTimer kt;
		kt.name = a_name;
		knownTimers.push_back(std::move(kt));
	}
	return knownTimers[it->second];
}

bool Profiler::CollectExternalFrames(std::unordered_map<std::string, float>& activeTimers)
{
	if (pendingExternal.empty())
		return false;
	// A render frame settles once samples of kExternalSettleFrames later frames arrived: the GPU finishes a queue's work in order,
	// and the margin covers the sources finishing on their own schedules. The last frames before timing stops wait until it
	// resumes. Should the frame number ever run backwards, frames above it would never settle, so past kMaxExternalFrames
	// waiting frames the oldest settle regardless.
	const uint64_t newest = pendingExternal.rbegin()->first;
	bool collected = false;
	while (!pendingExternal.empty()) {
		const auto oldest = pendingExternal.begin();
		if (oldest->first + kExternalSettleFrames > newest && pendingExternal.size() <= kMaxExternalFrames)
			break;
		// The settled frame's times are the current values; an earlier settled frame's give way to them.
		activeTimers.clear();
		for (const auto& [name, gpuMs] : oldest->second) {
			auto& known = Known(name);
			known.gpu.PushSample(gpuMs);
			known.lastSampleFrame = frameCounter.load(std::memory_order_relaxed);
			activeTimers[name] = gpuMs;
		}
		pendingExternal.erase(oldest);
		collected = true;
	}
	return collected;
}

void Profiler::CollectResults()
{
	const bool closed = std::exchange(frameClosed, false);
	if (closed) {
		collectedFrames++;
		PushSkipSamples();
	}
	// The newest settled frame's times, for the results' current values.
	std::unordered_map<std::string, float> frameTimers;
	if (!CollectExternalFrames(frameTimers) && !closed)
		return;

	RetireStaleTimers();

	// Each row's current value: its time in the last frame collected that ran it, else its last sample.
	totalTimeMs = 0.0f;
	results.clear();
	results.reserve(knownTimers.size());
	for (const auto& known : knownTimers) {
		TimerResult result;
		result.name = known.name;
		auto it = frameTimers.find(known.name);
		result.gpuTimeMs = it != frameTimers.end() ? it->second : known.gpu.lastMs;
		result.valid = true;
		result.historyBuffer = known.gpu.history;
		result.historyHead = known.gpu.head;
		result.historyCount = known.gpu.count;
		totalTimeMs += result.gpuTimeMs;
		results.push_back(std::move(result));
	}

	LogResultsIfRequested();
}

void Profiler::LogResultsIfRequested()
{
	// CS_PROFILER_LOG=<frames>: log the rolling averages every that many collected frames, for runs where
	// the menu cannot be read (automated validation, comparing two configurations from their logs).
	static const uint64_t interval = Switches::Number("CS_PROFILER_LOG");
	if (interval == 0 || collectedFrames - lastLoggedFrame < interval)
		return;
	lastLoggedFrame = collectedFrames;

	// The rolling GPU averages, as GetStatistics gives them to the menu. The results themselves carry only the last values.
	struct Row
	{
		const TimerResult* result;
		float avgMs;
		float p95Ms;
	};
	std::vector<Row> sorted;
	std::uint32_t gpuTimed = 0;
	for (const auto& r : results) {
		const auto it = knownTimerIndex.find(r.name);
		if (it == knownTimerIndex.end())
			continue;
		const auto& gpu = knownTimers[it->second].gpu;
		sorted.push_back({ &r, gpu.GetAverage(), gpu.GetPercentile(95.0f) });
		gpuTimed += r.gpuTimeMs > 0.0f;
	}
	std::sort(sorted.begin(), sorted.end(), [](const Row& a, const Row& b) { return a.avgMs > b.avgMs; });
	std::string line;
	for (const auto& row : sorted) {
		if (row.avgMs < 0.01f)
			continue;
		line += fmt::format(" | {} {:.2f}/p95 {:.2f}", row.result->name, row.avgMs, row.p95Ms);
	}
	logger::info("[Profiler] frame {} total {:.2f} ms, {} of {} timers with GPU time{}", collectedFrames, totalTimeMs, gpuTimed, results.size(), line);
}

double Profiler::QpcTicksToMs()
{
	LARGE_INTEGER freq;
	QueryPerformanceFrequency(&freq);
	return 1000.0 / static_cast<double>(freq.QuadPart);
}

Profiler::FrameStats Profiler::GetFrameStats() const
{
	return {
		.lastMs = frameHistory.lastMs,
		.avgMs = frameHistory.GetAverage(),
		.p95Ms = frameHistory.GetPercentile(95.0f),
		.p99Ms = frameHistory.GetPercentile(99.0f),
		.count = frameHistory.count
	};
}

std::vector<Profiler::TimerResult> Profiler::GetStatistics(std::string_view timerPrefix) const
{
	std::vector<TimerResult> snapshot;
	snapshot.reserve(results.size());
	for (const auto& live : results) {
		if (!live.name.starts_with(timerPrefix))
			continue;
		auto it = knownTimerIndex.find(live.name);
		if (it == knownTimerIndex.end())
			continue;
		const auto& known = knownTimers[it->second];
		auto result = live;
		result.avgMs = known.gpu.GetAverage();
		result.p95Ms = known.gpu.GetPercentile(95.0f);
		result.p99Ms = known.gpu.GetPercentile(99.0f);
		snapshot.push_back(std::move(result));
	}
	return snapshot;
}

void Profiler::RetireStaleTimers()
{
	const size_t before = knownTimers.size();
	std::erase_if(knownTimers, [this](const KnownTimer& known) {
		return frameCounter.load(std::memory_order_relaxed) - known.lastSampleFrame >= kTimerRetireFrames;
	});
	if (knownTimers.size() != before)
		RebuildTimerIndex();
}

void Profiler::RebuildTimerIndex()
{
	knownTimerIndex.clear();
	for (size_t i = 0; i < knownTimers.size(); i++)
		knownTimerIndex[knownTimers[i].name] = i;
}
