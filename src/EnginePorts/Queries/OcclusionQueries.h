#pragma once

// Occlusion queries the render graph counts: the sun's, which thins the glare. The render side opens a Bracket for the slot and counts its draw with an
// ORG query (QueryRing), and the game side takes the answer once that run's GPU work is done (Take). Nothing waits.
//
// Free of ORG and Vulkan includes, except BasicRHI's rhi.h for the record-time helpers.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <Render/RunRef.h>
#include <rhi.h>

namespace org
{
	class Resource;
}

namespace RenderGraph::Engine::OcclusionQueries
{
	/** @brief The sun's occlusion query (Main::RenderWorld's, query index 1). */
	inline constexpr std::int32_t kSunSlot = 0;
	inline constexpr std::uint32_t kSlots = 1;

	inline constexpr std::int32_t kNoSlot = -1;

	/** @brief Render-thread scope of one slot's query. A slot not committed by its end is skipped: it answers its last count, so the glare holds. */
	class Bracket
	{
	public:
		/** @brief a_tag comes back from Take (for the sun, the snapshot id it is drawn for). */
		Bracket(std::int32_t a_slot, std::uint64_t a_tag);
		~Bracket();
		Bracket(const Bracket&) = delete;
		Bracket& operator=(const Bracket&) = delete;

		std::int32_t Slot() const { return slot; }

		/** @brief Logged once per reason. */
		void Skip(std::string_view a_why);

	private:
		std::int32_t slot;
	};

	/**
	 * @brief The ORG queries of one client's runs. Each run's lease index owns a range of PerRun() queries, in chunks of kRunsPerChunk lease indices with
	 * a pool and a readback buffer each. The readbacks are graph resources the pass declares, so a chunk made after a build is only resolved from the
	 * next build. A range's counts are read at the next commit of its lease index, or earlier when Take finds the work done.
	 */
	class QueryRing
	{
	public:
		/** @brief Render thread, with the graph host up. */
		static std::shared_ptr<QueryRing> Create(std::string_view a_name, std::uint32_t a_perRun);

		std::uint32_t PerRun() const;

		static constexpr std::uint32_t kRunsPerChunk = 64;

		/** @brief Enough lease indices for 256 runs in flight, more than play reaches. */
		static constexpr std::uint32_t kSetupChunks = 4;

		/** @brief In chunk order, for the client's pass to declare as copy destinations. Any thread. */
		std::vector<std::shared_ptr<org::Resource>> Readbacks() const;

		/** @brief Record time, any thread. Invalid if the run's chunk was not made. */
		rhi::QueryPoolHandle Pool(const org::RunRef& a_run) const;
		std::uint32_t Index(const org::RunRef& a_run, std::uint32_t a_query) const;
		/** @brief Record time, outside any render pass, before any of the queries is begun. */
		void Reset(rhi::CommandList& a_commands, const org::RunRef& a_run, std::uint32_t a_first = 0, std::uint32_t a_count = ~0u) const;
		/**
		 * @brief Record time, outside any render pass, after the draws, for at most 32 queries. Ends empty queries for those not in a_begun, then resolves
		 * the range. If the range's readback is not among the a_declared the pass knew, its slots are skipped.
		 */
		void Resolve(rhi::CommandList& a_commands, const org::RunRef& a_run, std::uint32_t a_begun, std::size_t a_declared, std::uint32_t a_first = 0,
			std::uint32_t a_count = ~0u) const;
		/** @brief Record time, any thread. Without it Resolve marks the run unresolved, which only a recording does, so the list must not be submitted again. */
		bool Resolves(const org::RunRef& a_run, std::size_t a_declared) const;

		/**
		 * @brief Render thread. Maps a_slots[i] to query a_first + i. A slot named by several queries answers their sum. A second commit of the same run adds
		 * its queries. A staging run's slots read not-ready until the stage submits it.
		 * @return Whether a chunk was made, in which case the client's passes declare it from their next build.
		 */
		bool Commit(const org::RunRef& a_run, std::span<const std::int32_t> a_slots, std::uint32_t a_first = 0);
		/** @brief Render thread. The run last committed was submitted. */
		void Executed();

		struct State;
		explicit QueryRing(std::shared_ptr<State> a_state) :
			state(std::move(a_state)) {}

	private:
		std::shared_ptr<State> state;
	};

	/** @brief A slot was begun and its answer not taken yet. Any thread. */
	bool Pending(std::int32_t a_slot);

	/** @brief Game thread. Gives a slot's answer once, with the tag it was begun with. False while there is none. */
	bool Take(std::int32_t a_slot, std::uint32_t& a_count, std::uint64_t& a_tag);

	std::string Status();
}
