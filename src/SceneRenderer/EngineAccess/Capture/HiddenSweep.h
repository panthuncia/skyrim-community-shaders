#pragma once

// The one read of engine memory outside the write hooks and the captures: every update the main thread reads the hidden bits of a few
// objects of the live scene graph, round and round.
//
// Most stores to the hidden bit reach DCLF as events, from SceneWriterFramework's patches in the engine's code. A plugin that uses CommonLib's
// SetAppCulled has the store compiled into its own code, where nothing sees it. Without the sweep the scene mirror would keep the old bit
// until the object is captured again, and an object that the mod shows would stay away.
//
// The main thread sends what it read to the scene lane, with a number of the scene events' own order. The lane compares it with the
// mirror. A bit that differs becomes a hidden event, and goes on as one from a hook does. Nothing is drawn from the read itself.
//
// It repairs, up to a round late. Nothing may rely on when it comes. See engine-rules.md, rule 6.

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace SceneRenderer::HiddenSweep
{
	/**
	* @brief Child slots read an update. The actors' shares go to the world's when they are not used up. After a batch with many wrong bits
	* (ManyDiffer) the next updates read kManySlots, until a batch has few again: a mod that hides or shows the whole world is followed within a fraction
	* of a second then, and nothing is paid for it otherwise.
	*/
	inline constexpr std::uint32_t kSlots = 256;
	inline constexpr std::uint32_t kManySlots = 4096;
	inline constexpr std::uint32_t kPlayerSlots = 64;
	inline constexpr std::uint32_t kActorSlots = 64;

	/** @brief One object's bit. The address is a key. */
	struct Sample
	{
		std::uintptr_t packed = 0;

		Sample() = default;
		Sample(const void* a_object, bool a_hidden) :
			packed(reinterpret_cast<std::uintptr_t>(a_object) | (a_hidden ? 1u : 0u)) {}
		const void* Key() const { return reinterpret_cast<const void*>(packed & ~std::uintptr_t{ 1 }); }
		bool Hidden() const { return (packed & 1u) != 0; }
	};

	/** @brief One update's reads. There is a fixed number of them, that go back and forth between the main thread and the scene lane. */
	struct Batch
	{
		Batch* next = nullptr;
		std::uint64_t sequence = 0;  // SceneCapture::NextSequence before the first read: any store numbered below it is in them
		std::uint32_t count = 0;
		std::array<Sample, kManySlots> samples;

		std::span<const Sample> Samples() const { return { samples.data(), count }; }
	};

	/** @brief Main thread, at load, after the hidden stores' sites are known. a_site is the hidden events' site for what the sweep finds. */
	void Install(std::uint32_t a_site);
	/** @brief Any thread. Off, nothing is read. For tests. */
	void Enable(bool a_on);

	// ---- The scene lane ----

	std::uint32_t Site();
	/** @brief The oldest batch that is numbered below a_floor, or null. Every event numbered before it was taken by now. Give it back with Return. */
	Batch* Take(std::uint64_t a_floor);
	void Return(Batch* a_batch);

	/** @brief A bit that differs from the record. a_name and a_form say what it is on, for the log. */
	struct Mismatch
	{
		const void* key = nullptr;
		bool hidden = false;
		std::string_view name;
		std::uint32_t form = 0;  // of the nearest reference above it, 0 for none
	};
	void NoteMismatch(const Mismatch& a_mismatch);
	void NoteJudged(std::uint32_t a_unknown, std::uint32_t a_outranked);
	/** @brief Once for each batch: how many of its a_count bits differed. It sets how much the next updates read. */
	void NoteShare(std::uint32_t a_differ, std::uint32_t a_count);

	// ---- Reports ----

	struct RoundStats
	{
		std::uint64_t ended = 0;
		double milliseconds = 0.0, longestMilliseconds = 0.0;  // of those that ended. The first is their sum
	};
	struct Stats
	{
		std::uint64_t updates = 0;  // with a read
		std::uint64_t slots = 0, objects = 0;
		double microseconds = 0.0, medianMicroseconds = 0.0, longestMicroseconds = 0.0;  // the first is a sum
		double longestGapMilliseconds = 0.0;                                             // between two updates that read, in the world
		std::uint64_t noBatch = 0;                                                       // updates that read nothing, since the lane had all the batches
		std::uint64_t mismatches = 0, unknown = 0, outranked = 0;
		RoundStats player, actors, world;
	};
	/** @brief Any thread. The sums since the game started. */
	Stats Totals();
	/** @brief One line for the log. */
	std::string Describe(const Stats& a_now, const Stats& a_before);
}
