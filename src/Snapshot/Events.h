#pragma once

#include <cstdint>

// The events a frame snapshot carries. Free of engine types, so a CPU test covers how they are merged
// (tests/DrawcallLimitFixCPU/SnapshotEventsTests.cpp).
namespace Snapshot
{
	/** @brief One bit per event that happened since the previous snapshot. */
	enum class Event : std::uint32_t
	{
		None = 0,
		CameraCut = 1u << 0,       // the main camera jumped (position or direction): histories reset
		LoadStarted = 1u << 1,     // a loading screen began
		FirstAfterLoad = 1u << 2,  // the first snapshot captured after a loading screen ended
		Teleport = 1u << 3,        // the player jumped further than a step, or entered another interior or worldspace, without a loading screen
	};

	constexpr Event operator|(Event a, Event b) { return static_cast<Event>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b)); }

	/**
	* @brief The newest client size the window proc asked the renderer for (WM_SIZE, WM_WINDOWPOSCHANGED). A state, not a delta:
	* every snapshot carries the newest request, and serial moves with each one, so a render frame acts once on a new serial.
	*/
	struct WindowSize
	{
		std::uint64_t serial = 0;  // 0 before the first request
		std::uint32_t width = 0;
		std::uint32_t height = 0;
	};

	/**
	* @brief The events since the previous snapshot. A snapshot replaced before adoption hands its events on to the next one
	* (MergeOlder): flags OR, counters add. So a render frame sees every event of the game updates it skipped.
	*/
	struct Events
	{
		std::uint32_t flags = 0;
		std::uint32_t gameUpdates = 1;  // the game updates this snapshot stands for: 1 (0 for a frame-only one), plus every replaced snapshot folded in
		float gameDelta = 0.0f;         // the game time these updates advanced, summed over folded snapshots
		WindowSize windowSize{};        // the newest resize request at the capture; the newer serial wins when folded

		bool Has(Event a_event) const { return (flags & static_cast<std::uint32_t>(a_event)) != 0; }
		void Add(Event a_event) { flags |= static_cast<std::uint32_t>(a_event); }
		void MergeOlder(const Events& a_older)
		{
			flags |= a_older.flags;
			gameUpdates += a_older.gameUpdates;
			gameDelta += a_older.gameDelta;
			if (a_older.windowSize.serial > windowSize.serial)
				windowSize = a_older.windowSize;
		}
	};
}
