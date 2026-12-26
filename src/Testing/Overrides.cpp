// What single CS_TEST_ switches change in a run, each called from the one place it applies at (Testing.h).
#include "Testing/Testing.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Snapshot/EngineReads.h"
#	include "Utils/Switches.h"

#	include <algorithm>
#	include <chrono>
#	include <cstdint>
#	include <cstdlib>
#	include <dxgi.h>
#	include <immintrin.h>
#	include <winrt/base.h>

namespace Testing
{
	namespace
	{
		/**
		* CS_TEST_UPDATE_JITTER = "<min ms>,<max ms>[,<spike %>,<spike ms>]": each game update waits a random time in [min, max] after
		* the cap's wait, or, with the given chance, the spike's time instead. The cap's next slot stays put, so an interval is the
		* period plus this wait less the last one. Uneven update intervals, as a busy CPU gives them, for tests
		* of the presentation blend.
		*/
		struct JitterSetting
		{
			bool on = false;
			float minMs = 0.0f, maxMs = 0.0f, spikeChance = 0.0f, spikeMs = 0.0f;
		};

		const JitterSetting& TestUpdateJitter()
		{
			static const JitterSetting jitter = [] {
				JitterSetting j;
				const auto value = Switches::Value("CS_TEST_UPDATE_JITTER");
				float parts[4]{};
				int count = 0;
				for (std::size_t at = 0; at <= value.size() && count < 4;) {
					const auto end = (std::min)(value.find(',', at), value.size());
					parts[count++] = std::strtof(value.substr(at, end - at).c_str(), nullptr);
					at = end + 1;
				}
				if (value.empty() || count < 2 || parts[1] < parts[0] || parts[0] < 0.0f)
					return j;
				j = { true, parts[0], parts[1], std::clamp(parts[2], 0.0f, 100.0f) / 100.0f, (std::max)(parts[3], 0.0f) };
				logger::info("[Snapshot] CS_TEST_UPDATE_JITTER: each update waits {}-{} ms, {:.0f}% of them {} ms", j.minMs, j.maxMs, j.spikeChance * 100.0f, j.spikeMs);
				return j;
			}();
			return jitter;
		}
	}

	UpdateJitter::~UpdateJitter()
	{
		const auto& jitter = TestUpdateJitter();
		if (!jitter.on)
			return;
		thread_local std::uint64_t state = 0x9E3779B97F4A7C15ull;
		const auto next = [] {
			state ^= state << 13;
			state ^= state >> 7;
			state ^= state << 17;
			return static_cast<float>(state >> 40) / static_cast<float>(1ull << 24);
		};
		const float ms = next() < jitter.spikeChance ? jitter.spikeMs : jitter.minMs + (jitter.maxMs - jitter.minMs) * next();
		const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(static_cast<std::int64_t>(ms * 1000.0f));
		// A spin: a sleep's granularity would round the short waits.
		while (std::chrono::steady_clock::now() < until)
			_mm_pause();
	}

	void TakeAdapter(IDXGIFactory* a_factory)
	{
		const auto wanted = Switches::Value("CS_TEST_ADAPTER");
		auto* renderer = wanted.empty() ? nullptr : CS_ENGINE_READ(Renderer, CapturePoint, RE::BSGraphics::Renderer::GetSingleton());
		if (!renderer)
			return;
		winrt::com_ptr<IDXGIAdapter> adapter;
		for (UINT i = 0; SUCCEEDED(a_factory->EnumAdapters(i, adapter.put())) && adapter; ++i) {
			DXGI_ADAPTER_DESC desc{};
			adapter->GetDesc(&desc);
			adapter = nullptr;
			if (!Util::WStringToString(desc.Description).contains(wanted))
				continue;
			renderer->GetRuntimeData().uiAdapter = i;
			logger::info("[Display] CS_TEST_ADAPTER: the game gets GPU {}", i);
			return;
		}
		logger::error("[Display] CS_TEST_ADAPTER: no GPU's name contains '{}'", wanted);
	}

	bool HoldUnfocused(std::atomic<bool>& a_unfocused)
	{
		static const bool s_force = Switches::On("CS_TEST_UNFOCUSED");
		if (s_force)
			a_unfocused.store(true, std::memory_order_relaxed);
		return s_force;
	}

	void PinCompositeSize(std::uint32_t& a_groupsX, std::uint32_t& a_groupsY)
	{
		if (static const bool pinned = Switches::On("CS_TEST_PIN_COMPOSITE_SIZE"); pinned) {
			static std::uint32_t smallestX = UINT32_MAX, smallestY = UINT32_MAX;
			a_groupsX = smallestX = std::min(smallestX, a_groupsX);
			a_groupsY = smallestY = std::min(smallestY, a_groupsY);
		}
	}
}

#else

namespace Testing
{
	UpdateJitter::~UpdateJitter() {}
	void TakeAdapter(IDXGIFactory*) {}
	bool HoldUnfocused(std::atomic<bool>&) { return false; }
	void PinCompositeSize(std::uint32_t&, std::uint32_t&) {}
}

#endif
