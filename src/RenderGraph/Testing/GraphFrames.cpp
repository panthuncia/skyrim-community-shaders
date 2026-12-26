#include "RenderGraph/Testing/GraphFrames.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "RenderGraph/Frame/FrameDriver.h"
#	include "Snapshot/Publication.h"
#	include "Testing/Testing.h"

#	include <map>
#	include <mutex>
#	include <string>

namespace RenderGraph::TestSupport::GraphFrames
{
	namespace
	{
		/** @brief One client's counts. A frame counts once, however many taps it ran. */
		struct Counts
		{
			std::uint64_t graph = 0;
			std::uint64_t firstGraphFrame = 0;
			std::uint64_t firstGraphSnapshot = 0;  // the snapshot the first graph frame rendered
			std::uint64_t lastGraphFrame = 0;
		};

		struct GraphFrameTable
		{
			std::mutex mutex;
			std::map<std::string, Counts, std::less<>> clients;
		};

		GraphFrameTable& GraphFrameState()
		{
			static GraphFrameTable table;
			return table;
		}
	}

	void Note(std::string_view a_client, std::uint64_t a_frame)
	{
		if (!a_frame)
			return;
		auto& table = GraphFrameState();
		const std::lock_guard lock(table.mutex);
		auto it = table.clients.find(a_client);
		if (it == table.clients.end())
			it = table.clients.try_emplace(std::string(a_client)).first;
		auto& counts = it->second;
		if (counts.lastGraphFrame == a_frame)
			return;
		if (!counts.graph) {
			counts.firstGraphFrame = a_frame;
			counts.firstGraphSnapshot = Snapshot::CurrentId();
		}
		counts.lastGraphFrame = a_frame;
		++counts.graph;
	}

	void Report()
	{
		auto& table = GraphFrameState();
		nlohmann::json clients = nlohmann::json::object();
		std::string line;
		{
			const std::lock_guard lock(table.mutex);
			for (const auto& [id, counts] : table.clients) {
				clients[id] = { { "graph", counts.graph }, { "first_graph_frame", counts.firstGraphFrame }, { "first_graph_snapshot", counts.firstGraphSnapshot } };
				line += fmt::format("{}{} {}", line.empty() ? "" : ", ", id, counts.graph);
			}
		}
		const std::uint64_t frames = RenderGraph::Frame::Driver::Current().frame;
		// Graph frames are rendered frames; the snapshot is the game frame the last one rendered.
		const std::uint64_t snapshot = Snapshot::CurrentId();
		logger::info("[ORG] graph frames at exit, of {} frames, snapshot {} (client graph frames): {}", frames, snapshot, line.empty() ? "none ran" : line);
		::Testing::SetReport("graph_frames", { { "frames", frames }, { "snapshot", snapshot }, { "clients", std::move(clients) } });
	}
}

#endif
