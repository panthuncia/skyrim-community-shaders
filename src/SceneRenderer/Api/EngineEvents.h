#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace SceneRenderer::Api
{
	class OwnedRootsChange;
	class KeySink;

	/**
	 * @brief Hears about the owned fade roots: those whose entries DCLF has whole. Called per change.
	 *
	 * - changed: the game half. Roots that left come before roots that joined, and stay alive during the call.
	 * - updateEntry: main thread at Main::Update's entry, in registration order.
	 * - afterWrites: main thread, after every updateEntry.
	 */
	struct OwnedRootsObserver
	{
		void (*changed)(const OwnedRootsChange& a_change) = nullptr;
		void (*updateEntry)() = nullptr;
		void (*afterWrites)() = nullptr;
	};

	enum class ChannelKind : std::uint8_t
	{
		// Pushed from any thread after the engine write. The drain never dereferences them.
		Keys,
		// On the scene's own event stack, ordered with the attaches and detaches around them. No drain.
		SceneStack,
	};

	/**
	 * @brief Where in a scene pass a channel's keys are applied. They are all drained at the pass's start, so a writer that also pushes a
	 * mirror update pushes the update before the key.
	 *
	 * - BeforeStructural: after Core's fade snaps and amounts, before property and node events.
	 * - AfterSwitches: after the switch events, before the leaf holds.
	 * - AfterBatch: SceneStack only, with no keys: the component applies what it took itself.
	 */
	enum class ChannelApply : std::uint8_t
	{
		BeforeStructural,
		AfterSwitches,
		AfterBatch,
	};

	enum class WakeSource : std::uint8_t
	{
		None,
		Pass,
	};

	struct EngineChannelId
	{
		std::uint32_t index = ~0u;
		explicit operator bool() const { return index != ~0u; }
		bool operator==(const EngineChannelId&) const = default;
	};

	/**
	 * @brief A feature's own key queue, fed by its hooks and drained by every scene pass into the components' keys hooks.
	 *
	 * - namesKeys: the writers' events carry no value of their own, so the mirror parity counts these keys as named.
	 * - drain: scene lane, the only consumer. Moves every key pushed so far into a_sink, oldest first.
	 * - push: optional, any thread, lock-free. Lets another feature's hooks push into this channel.
	 */
	struct EngineChannel
	{
		std::string_view name;
		ChannelKind kind = ChannelKind::Keys;
		ChannelApply apply = ChannelApply::AfterSwitches;
		WakeSource wake = WakeSource::None;
		bool namesKeys = false;
		std::size_t (*drain)(KeySink& a_sink) = nullptr;
		void (*push)(const void* a_key) = nullptr;
	};

	/** @brief A SceneStack event. Pinned roots stay alive while the batch holds its pins. Never dereference the named ones. */
	struct Stacked
	{
		std::uint64_t token = 0;
		std::span<const void* const> pinned, named;
		std::uint64_t stampNs = 0;
		std::uint32_t stampFrame = 0;
	};

	/**
	 * @brief Lets a feature skip engine show stores. The stubs test `open` and call `vetoes` only while it is non-zero.
	 * A vetoed store raises no hidden event.
	 */
	struct ShowVeto
	{
		const std::atomic<std::uint32_t>* open = nullptr;
		bool (*vetoes)(const void* a_object) = nullptr;
	};

	/** @brief A feature's own engine writer whose hook pushes move events, counted under its name in the report. */
	struct MoveWriterId
	{
		std::uint32_t index = ~0u;
		explicit operator bool() const { return index != ~0u; }
		bool operator==(const MoveWriterId&) const = default;
	};

	/** @brief Who receives a move event. Placements is for keys only FrameValues knows, such as a BSOrderedNode. */
	enum class MoveReach : std::uint8_t
	{
		ScenePass,
		WithPlacements,
		Placements,
	};

	/**
	 * @brief A node class whose OnVisible visits its own ordered list instead of its children, such as a BGSDecalNode's decals.
	 * capture runs once per captured node, in a copy group member or under the engine call that holds the node.
	 */
	struct NodeCaptureContribution
	{
		std::string_view name;
		const void* (*rtti)() = nullptr;
		void (*capture)(const void* a_node, std::vector<const void*>& a_out) = nullptr;
	};

	/** @brief Node record fields a feature's hook may push. FadeAmount is the fade node's float at +0x100. */
	inline constexpr std::uint32_t kNodeFieldCaptured = 1u << 21;
	inline constexpr std::uint32_t kNodeFieldFadeAmount = 1u << 20;
}
