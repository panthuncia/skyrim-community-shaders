#pragma once

#include <cstdint>

// Free of engine types, for the CPU test of the merging (tests/DrawcallLimitFixCPU/SnapshotEventsTests.cpp).
namespace Snapshot
{
	/** @brief The newest client size the window proc asked the renderer for. Every snapshot carries it, and a render frame acts once on a new serial. */
	struct WindowSize
	{
		std::uint64_t serial = 0;  // 0 before the first request
		std::uint32_t width = 0;
		std::uint32_t height = 0;
	};

	struct Events
	{
		bool breaksHistory = false;     // a camera cut, a teleport, or a loading screen's start or end since the previous snapshot
		std::uint32_t gameUpdates = 1;  // the game updates this snapshot stands for: 0 for a frame-only one, more with replaced snapshots folded in
		float gameDelta = 0.0f;         // the game time they advanced
		WindowSize windowSize{};        // the newest at the capture

		void MergeOlder(const Events& a_older)
		{
			breaksHistory |= a_older.breaksHistory;
			gameUpdates += a_older.gameUpdates;
			gameDelta += a_older.gameDelta;
			if (a_older.windowSize.serial > windowSize.serial)
				windowSize = a_older.windowSize;
		}
	};
}
