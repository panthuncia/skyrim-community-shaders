#include "Features/CameraLatencyFix/InputTap.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>

namespace CameraLatency::InputTap
{
	namespace
	{
		// DIMOUSESTATE2, the state BSWin32MouseDevice::Poll asks for (size 0x14).
		struct MouseState
		{
			std::int32_t x = 0, y = 0, z = 0;
			std::array<std::uint8_t, 8> buttons{};
		};
		static_assert(sizeof(MouseState) == 0x14);

		// IDirectInputDevice8's methods by vtable slot, as BSDirectInputManager::GetDeviceState (SE 0x140c16650, AE 0x140cda670)
		// calls them: Acquire, then Poll, then GetDeviceState.
		constexpr std::size_t kAcquire = 7, kGetDeviceState = 9, kPoll = 25;

		struct Tap
		{
			std::mutex mutex;  // around each real read: a device call, never a frame wait
			void* device = nullptr;
			std::int64_t readX = 0, readY = 0, readZ = 0;     // every count read
			std::int64_t givenX = 0, givenY = 0, givenZ = 0;  // the counts handed to the game
			double virtualX = 0.0, virtualY = 0.0;            // counts from no device, consumed when applied
			std::array<std::uint8_t, 8> buttons{};            // the newest read's
			bool gameReadOk = false;
			std::chrono::steady_clock::time_point gameReadAt{};
			std::atomic<std::uint64_t> gameReads{ 0 }, renderReads{ 0 }, failedReads{ 0 }, skipped{ 0 };
			std::atomic<bool> installed{ false };
		};

		Tap& Get()
		{
			static Tap tap;
			return tap;
		}

		/** @brief One real read, as the engine's wrapper does it. False when the device refused (its state is zero then). */
		bool ReadDevice(void* a_device, MouseState& a_state)
		{
			auto** vtable = *static_cast<void***>(a_device);
			using Call = long (*)(void*);
			using GetState = long (*)(void*, std::uint32_t, void*);
			const auto acquired = reinterpret_cast<Call>(vtable[kAcquire])(a_device);
			// The engine takes DI_OK (0) and S_FALSE (1, already acquired) as success.
			if (static_cast<unsigned long>(acquired) > 1) {
				a_state = {};
				return false;
			}
			reinterpret_cast<Call>(vtable[kPoll])(a_device);
			if (reinterpret_cast<GetState>(vtable[kGetDeviceState])(a_device, sizeof(MouseState), &a_state) < 0) {
				a_state = {};
				return false;
			}
			return true;
		}

		void Add(Tap& a_tap, const MouseState& a_state)
		{
			a_tap.readX += a_state.x;
			a_tap.readY += a_state.y;
			a_tap.readZ += a_state.z;
			a_tap.buttons = a_state.buttons;
		}

		// BSWin32MouseDevice::Poll's call of BSDirectInputManager::GetDeviceState(manager, device, 0x14, &dInputNextState).
		struct MouseRead
		{
			static void thunk(void* a_manager, void* a_device, std::uint32_t a_size, void* a_state)
			{
				if (!a_device || a_size != sizeof(MouseState)) {
					func(a_manager, a_device, a_size, a_state);
					return;
				}
				auto& tap = Get();
				MouseState state;
				std::scoped_lock lock(tap.mutex);
				tap.device = a_device;
				tap.gameReadOk = ReadDevice(a_device, state);
				tap.gameReadAt = std::chrono::steady_clock::now();
				tap.gameReads.fetch_add(1, std::memory_order_relaxed);
				if (tap.gameReadOk)
					Add(tap, state);
				else
					tap.failedReads.fetch_add(1, std::memory_order_relaxed);
				// The game gets every count read since it last read, the render side's reads included, and the newest buttons.
				MouseState out;
				out.x = static_cast<std::int32_t>(tap.readX - tap.givenX);
				out.y = static_cast<std::int32_t>(tap.readY - tap.givenY);
				out.z = static_cast<std::int32_t>(tap.readZ - tap.givenZ);
				out.buttons = tap.gameReadOk ? tap.buttons : std::array<std::uint8_t, 8>{};
				tap.givenX = tap.readX;
				tap.givenY = tap.readY;
				tap.givenZ = tap.readZ;
				std::memcpy(a_state, &out, sizeof(out));
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void Install()
	{
		const auto site = REL::RelocationID(67491, 68802).address() + REL::Relocate(0x5F, 0x74);
		if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8)
			SKSE::stl::report_and_fail("Camera Latency Fix: the mouse poll's device read is not the engine's call (another mod patched it)");
		stl::write_thunk_call<MouseRead>(site);
		Get().installed.store(true, std::memory_order_release);
		logger::info("[CameraLatencyFix] input tap: the mouse poll's device read is hooked");
	}

	bool Installed()
	{
		return Get().installed.load(std::memory_order_acquire);
	}

	TapCounts Consumed()
	{
		auto& tap = Get();
		std::scoped_lock lock(tap.mutex);
		return { static_cast<double>(tap.givenX) + tap.virtualX, static_cast<double>(tap.givenY) + tap.virtualY };
	}

	TapCounts Read()
	{
		auto& tap = Get();
		std::scoped_lock lock(tap.mutex);
		// Only while the game reads the device itself: an unacquired device (the window in the background) gives nothing, and a game
		// that stopped polling (a load) has no use for the counts.
		if (tap.device && tap.gameReadOk && std::chrono::steady_clock::now() - tap.gameReadAt < std::chrono::milliseconds(250)) {
			MouseState state;
			if (ReadDevice(tap.device, state)) {
				Add(tap, state);
				tap.renderReads.fetch_add(1, std::memory_order_relaxed);
			} else
				tap.failedReads.fetch_add(1, std::memory_order_relaxed);
		} else
			tap.skipped.fetch_add(1, std::memory_order_relaxed);
		return { static_cast<double>(tap.readX) + tap.virtualX, static_cast<double>(tap.readY) + tap.virtualY };
	}

	void ConsumeVirtual(TapCounts a_counts)
	{
		auto& tap = Get();
		std::scoped_lock lock(tap.mutex);
		tap.virtualX += a_counts.x;
		tap.virtualY += a_counts.y;
	}

	TapStats GetStats()
	{
		const auto& tap = Get();
		return { tap.gameReads.load(std::memory_order_relaxed), tap.renderReads.load(std::memory_order_relaxed), tap.failedReads.load(std::memory_order_relaxed),
			tap.skipped.load(std::memory_order_relaxed) };
	}
}
