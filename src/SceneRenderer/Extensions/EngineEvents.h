#pragma once

#include "SceneRenderer/Api/EngineEvents.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace RE
{
	class BSGeometry;
	class NiAVObject;
}

namespace SceneRenderer::Api
{
	class OwnedRootsChange
	{
	public:
		const std::vector<const RE::NiAVObject*>& left;
		const std::vector<const RE::NiAVObject*>& joined;
	};

	// Where an engine channel's drain puts its keys: the pass's batch, a load screen's named keys, or nowhere.
	class KeySink
	{
	public:
		explicit KeySink(std::vector<const void*>* a_out) :
			out(a_out) {}

		void operator()(const void* a_key) const
		{
			if (out)
				out->push_back(a_key);
		}

	private:
		std::vector<const void*>* out;
	};
}

namespace SceneRenderer::Extensions
{
	// Grow it before registering more.
	inline constexpr std::uint32_t kEngineChannelSlots = 6;
	// Marks a channel id as a need resolved by name. The low bits are the need's slot.
	inline constexpr std::uint32_t kEngineChannelNeedBit = 1u << 31;
	inline constexpr std::uint32_t kEngineChannelNeedSlots = 2;
	// Main thread, at the end of InstallFeatures. Unbound needs drop their pushes.
	void BindEngineChannelNeeds(std::span<const std::string> a_needs);
	// Any thread, lock-free, after the store it reports. Dropped before needs are bound, for an unbound need, or for a channel without push.
	void PushChannelKey(Api::EngineChannelId a_channel, const void* a_key);

	// Main thread, before InstallFeatures. The hidden-node source's site count. Reserved sites come after these.
	void NoteHiddenSourceSites(std::uint32_t a_sites);
	std::uint32_t HiddenSourceSites();

	// Pushes from the features' engine hooks. Any thread, after InstallFeatures, after the store they report and in order with the
	// thread's earlier pushes.
	// a_pinned stay pinned until the batch is released. Ignored for token 0 or once the tracker has stopped.
	void PushStacked(Api::EngineChannelId a_channel, std::uint64_t a_token, std::span<RE::NiAVObject* const> a_pinned, std::span<RE::NiAVObject* const> a_named);
	// Only if the channel's wake is Pass.
	void WakeChannel(Api::EngineChannelId a_channel);
	// A store to a_object's kHidden bit.
	void PushReservedHidden(const RE::NiAVObject* a_object, std::uint32_t a_site);
	// A store to a ranged geometry's segments.
	void PushRangesUpdate(const RE::BSGeometry* a_geometry);
	// A palette geometry outgrew its block (GeometryTypeContribution::paletteUnits). Its record is captured again and its block regrown.
	void PushPaletteUnitsUpdate(const RE::BSGeometry* a_geometry);
	// Core's and reserved. Grow it before reserving more.
	inline constexpr std::uint32_t kMoveWriterSlots = 13;
	// Main thread, before DCLF's threads start and before the writer's hooks go in. Core's writers keep slots 0, 1, 5, 6, 8, 9 and 10,
	// and reserved ones fill the free slots in order, so report order stays stable.
	Api::MoveWriterId ReserveMoveWriter(std::string_view a_name);
	// Any thread, in a reserved writer's hook after the write. A null key is counted but not pushed.
	void PushReservedMove(Api::MoveWriterId a_writer, const void* a_key, Api::MoveReach a_reach);

	// Main thread, at install. Owned-roots observers are called only once it is installed.
	void NoteEntryOwnershipInstalled();
	bool EntryOwnershipInstalled();
	// The entry ownership's calls, each to every owned-roots observer in order.
	void OwnedRootsChanged(const Api::OwnedRootsChange& a_change);
	void OwnedRootsUpdateEntry();
	void OwnedRootsAfterWrites();
	// DCLF's main-camera verdicts as written at Main::Update's entry. Main thread, after that point. Reads no engine memory.
	// Visible if none is written yet.
	bool OwnedRootVerdict(const void* a_root);
	// For any root DCLF lists. Returns false when it has no verdict.
	bool ListedVerdictOf(const void* a_root, bool& a_visible);

	// Holds this thread's switch index events until the outermost hold ends, then pushes one per switch with its final index. An engine
	// pass that stores a switch twice (BSTreeManager's list loop: the full model, then the LOD child past the near cap) would otherwise
	// let a scene pass publish the first store, and the tree would draw its other level for a frame.
	class SwitchEventHold
	{
	public:
		SwitchEventHold();
		~SwitchEventHold();
		SwitchEventHold(const SwitchEventHold&) = delete;
		SwitchEventHold& operator=(const SwitchEventHold&) = delete;
	};
}
