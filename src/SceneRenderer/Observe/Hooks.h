#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

namespace RE
{
	class BSRenderPass;
}

namespace DCLF::Diagnostics
{
	/**
	 * @brief Hook points where the main path announces what happened, for parity checks and the compatibility monitor. The main path reaches
	 * diagnostics only through Observe(), Policy:: questions and these. It never reads a parity switch.
	 *
	 * Observers subscribe at Install, before DCLF's threads start, and the registry is read-only after that, so Notify takes no lock. An
	 * observer runs on its Notify's thread and must not change what the main path does. Such a change is a Policy question. Switchable
	 * observers run only while SetSwitchableArmed has them on, and a recorder only while it records (SetRecording).
	 */
	namespace Detail
	{
		template <class Event>
		inline std::atomic<bool> armed{ false };
		template <class Event>
		inline std::vector<void (*)(const Event&)> observers;
		template <class Event>
		inline std::atomic<bool> switchableArmed{ false };
		template <class Event>
		inline std::vector<void (*)(const Event&)> switchableObservers;
		template <class Event>
		inline std::atomic<bool> recording{ false };
		template <class Event>
		inline std::vector<void (*)(const Event&)> recorders;
		inline std::vector<void (*)(bool)> switchableArms;

		template <class Event>
		void Rearm()
		{
			armed<Event>.store(!observers<Event>.empty() || switchableArmed<Event>.load(std::memory_order_relaxed) || recording<Event>.load(std::memory_order_relaxed),
				std::memory_order_relaxed);
		}
	}

	/** @brief Test this first when the payload is costly to build. */
	template <class Event>
	inline bool Armed()
	{
		return Detail::armed<Event>.load(std::memory_order_relaxed);
	}

	template <class Event>
	inline void Notify(const Event& a_event)
	{
		if (Detail::armed<Event>.load(std::memory_order_relaxed)) [[unlikely]] {
			for (auto* observer : Detail::observers<Event>)
				observer(a_event);
			if (Detail::switchableArmed<Event>.load(std::memory_order_relaxed))
				for (auto* observer : Detail::switchableObservers<Event>)
					observer(a_event);
			if (Detail::recording<Event>.load(std::memory_order_relaxed))
				for (auto* recorder : Detail::recorders<Event>)
					recorder(a_event);
		}
	}

	/** @brief A hook point that carries only which point it is. Observers read what they need from the modules. */
	template <auto Point>
	struct On
	{
	};

	/** @brief For example Notify<ScenePoint::MirrorProbePoint>(). */
	template <auto Point>
	inline void Notify()
	{
		Notify(On<Point>{});
	}

	/** @brief Install only. */
	template <class Event>
	void Subscribe(void (*a_observer)(const Event&))
	{
		Detail::observers<Event>.push_back(a_observer);
		Detail::armed<Event>.store(true, std::memory_order_relaxed);
	}

	/** @brief Install only. Runs while the switchable observers are armed. */
	template <class Event>
	void SubscribeSwitchable(void (*a_observer)(const Event&))
	{
		if (Detail::switchableObservers<Event>.empty())
			Detail::switchableArms.push_back([](bool a_on) {
				Detail::switchableArmed<Event>.store(a_on, std::memory_order_relaxed);
				Detail::Rearm<Event>();
			});
		Detail::switchableObservers<Event>.push_back(a_observer);
	}

	/** @brief Install only. Runs while SetRecording has it on. An event has one recorder's owner. */
	template <class Event>
	void SubscribeRecorder(void (*a_recorder)(const Event&))
	{
		Detail::recorders<Event>.push_back(a_recorder);
	}

	/** @brief Render thread. A Notify under way on another thread may still reach them. */
	template <class Event>
	void SetRecording(bool a_on)
	{
		Detail::recording<Event>.store(a_on, std::memory_order_relaxed);
		Detail::Rearm<Event>();
	}

	/** @brief Install only. Runs while the switchable observers are armed. */
	template <auto Point>
	void SubscribeSwitchable(void (*a_observer)(const On<Point>&))
	{
		SubscribeSwitchable<On<Point>>(a_observer);
	}

	/** @brief Render thread, frame start. */
	inline void SetSwitchableArmed(bool a_on)
	{
		for (auto* arm : Detail::switchableArms)
			arm(a_on);
	}

	/** @brief Install only. */
	template <auto Point>
	void Subscribe(void (*a_observer)(const On<Point>&))
	{
		Subscribe<On<Point>>(a_observer);
	}

	// Frame events, render thread, in frame order.

	/** @brief Main::Draw's early hook, every frame. */
	struct FrameBegin
	{
	};

}
