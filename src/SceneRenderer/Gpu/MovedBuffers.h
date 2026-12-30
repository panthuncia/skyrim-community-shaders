#pragma once

// The buffers whose place or bytes changed under a registry's imports, for users that keep refs across frames, each with a cursor.

#include <ORGModuleServices/Async/KeptState.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

struct ID3D11Buffer;

namespace SceneRenderer
{
	/** @brief Its registry's thread only. */
	class MovedBuffers
	{
	public:
		using Cursor = org::async::LogCursor;

		void Note(ID3D11Buffer* a_buffer) { log.Push(a_buffer); }
		/** @brief Before a frame's notes, so a user that read the frame before still reads them all. */
		void Trim() { log.Trim(kKept); }
		void Invalidate() { log.Invalidate(); }

		/** @brief The moves since a_cursor last read, sorted and each once. False on the first read or past the log's reach: check everything kept. */
		bool Read(Cursor& a_cursor, std::vector<ID3D11Buffer*>& a_moved) const
		{
			a_moved.clear();
			const bool reached = a_cursor.Continues(log, 0);
			if (reached) {
				const auto unread = a_cursor.Unread(log);
				a_moved.assign(unread.begin(), unread.end());
				if (a_moved.size() > 1) {
					std::sort(a_moved.begin(), a_moved.end());
					a_moved.erase(std::unique(a_moved.begin(), a_moved.end()), a_moved.end());
				}
			}
			a_cursor.Restart(0);
			a_cursor.Advance(log);
			return reached;
		}

	private:
		static constexpr std::size_t kKept = 1u << 14;
		org::async::EventLog<ID3D11Buffer*> log;
	};
}
