#pragma once

// The client lifecycle every DCLF engine draw family shares. The commit, batch checks, programs and passes stay the family's, because each
// binds other targets and frame resources. Render thread unless a function says otherwise.

#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/FrameAnchors.h"
#include "SceneRenderer/EngineAccess/Family/DrawStorage.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"

#include <ORGModuleServices/Async/PublishedValue.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace SceneRenderer::Family
{
	/** @brief What a client hands from the render thread to the graph. A family's client state derives from it. */
	template <class Run>
	struct ClientState
	{
		std::string id;
		FrameAnchors::Anchor anchor = FrameAnchors::Anchor::EngineDraws;
		// Written by the render thread, read by the host's thread through Current().
		org::async::PublishedValue<const Run> run;
		// What run reads, for the commits of its submission. Null outside Client::Submit. Render thread.
		std::shared_ptr<const Owners> owners;
		// True while the client's anchor runs for its withheld batch. The registration's active reads it.
		bool pending = false;
		std::atomic<std::uint64_t> executed{ 0 };  // runs submitted with this client's passes

		/** @brief Any thread. The run the next commit takes. */
		std::shared_ptr<const Run> Current() const { return run.Load(); }

		/** @brief The host's thread. True for the first run, which the family logs. */
		bool CountExecuted() { return executed.fetch_add(1, std::memory_order_relaxed) == 0; }
	};

	/** @brief For a client whose registration depends on nothing that changes: its targets are imported once at setup. */
	struct NoKey
	{
		bool operator==(const NoKey&) const = default;
	};

	/** @brief Run needs draws and owners. State derives from ClientState<Run>. kCount is the number of client slots, one per view. */
	template <class Run, class State, std::size_t kCount = 1>
	class Client
	{
		static_assert(std::is_base_of_v<ClientState<Run>, State>, "a family's client state derives from Family::ClientState");

	public:
		/** @brief a_family must outlive it (a literal). */
		explicit Client(std::string_view a_family) :
			family(a_family) {}

		/** @brief Main thread, at setup. The client registers with the next frame revision, adopted before the first world frame. */
		template <class Key>
		void Declare(std::size_t a_index, std::shared_ptr<State> a_client, ::RenderGraph::Frame::Dependencies a_dependencies,
			std::function<std::optional<Key>(const ::RenderGraph::Frame::Inputs&)> a_key, std::function<bool(const Key&, FrameAnchors::ClientDesc&)> a_make)
		{
			auto make = [made = std::move(a_make), client = a_client](const Key& a_from, FrameAnchors::ClientDesc& a_desc) {
				if (!made(a_from, a_desc))
					return false;
				a_desc.commit = [client, commit = std::move(a_desc.commit)](const FrameAnchors::Point& a_point) {
					FrameAnchors::HoldForRun(client->owners);
					commit(a_point);
				};
				return true;
			};
			declarations[a_index] = ::RenderGraph::Frame::DeclareClient<Key>(a_client->id, std::move(a_dependencies), std::move(a_key), std::move(make));
			clients[a_index] = std::move(a_client);
		}

		/** @brief Null when it was not declared. */
		const std::shared_ptr<State>& At(std::size_t a_index) const { return a_index < kCount ? clients[a_index] : None(); }

		/** @brief Render thread. Whether the graph draws the client's batch now, at its anchor in a_segment (HeldForBatch). */
		bool CanTake(std::size_t a_index, std::uint32_t a_segment) const
		{
			const auto& client = At(a_index);
			return client ? Family::HeldForBatch(family, client->id, declarations[a_index].Registered(), a_segment, client->anchor) :
			                Family::HeldForBatch(family, "its undeclared client", false, a_segment, FrameAnchors::Anchor::EngineDraws);
		}

		/** @brief Any thread. A frame revision registered the client, so its passes are in the graphs. */
		bool Registered(std::size_t a_index) const { return At(a_index) && declarations[a_index].Registered(); }

		/** @brief Keeps the imports and leases of a batch that ran nothing for the next frame's batch (RecentOwners). */
		void Keep(Owners&& a_owners) { RecentOwners::Add(std::make_shared<const Owners>(std::move(a_owners))); }

		/** @brief Runs the client's anchor. The submission holds the run's owners until the GPU is done. False when nothing submitted (logged). */
		bool Submit(std::size_t a_index, std::shared_ptr<Run> a_run)
		{
			if (!a_run)
				return false;
			const auto& client = At(a_index);
			if (!client)
				return false;
			client->owners = std::make_shared<const Owners>(std::move(a_run->owners));
			RecentOwners::Add(client->owners);
			++runs;
			draws += a_run->draws.size();
			client->run.Publish(std::move(a_run));
			const bool ran = Family::RunClient(family, client->id, client->anchor, client->pending);
			client->owners.reset();
			return ran;
		}

		std::uint64_t Runs() const { return runs; }

		std::uint64_t Draws() const { return draws; }

		/** @brief Any thread. */
		std::uint64_t Executed() const
		{
			std::uint64_t executed = 0;
			for (const auto& client : clients)
				if (client)
					executed += client->executed.load(std::memory_order_relaxed);
			return executed;
		}

	private:
		static const std::shared_ptr<State>& None()
		{
			static const std::shared_ptr<State> none;
			return none;
		}

		std::string_view family;
		std::array<std::shared_ptr<State>, kCount> clients{};
		std::array<::RenderGraph::Frame::DeclaredClient, kCount> declarations{};
		std::uint64_t runs = 0, draws = 0;
	};
}
