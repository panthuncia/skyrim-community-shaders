#pragma once

// Scene lane only, except the replies queue, which the import lane fills.

#include <cstdint>
#include <memory>
#include <vector>

#include <ankerl/unordered_dense.h>

#include "EnginePorts/Textures/GpuTextures.h"
#include "SceneRenderer/Runtime/KeptState.h"
#include "SceneRenderer/Scene/Model/Lookups.h"
#include "SceneRenderer/Scene/SceneWake.h"

struct ID3D11ShaderResourceView;

namespace SceneRenderer
{
	/**
	 * @brief The material slots' texture bindings. A new or changed record requests bindings for its views, and answers arrive as events in
	 * `replies` for the next pass. `cache` holds the owners weakly, so an import nobody holds goes. The entries live in the lookups. This
	 * holds only what is not published.
	 */
	struct MaterialBindings
	{
		struct Cached
		{
			std::weak_ptr<const void> owner;
			std::uint32_t index = Lookups::kNone;
		};
		struct Stats
		{
			std::uint64_t requested = 0;  // views asked of the import lane
			std::uint64_t answered = 0;
			std::uint64_t rejected = 0;
			std::uint64_t stale = 0;   // answers to a request made before a reset
			std::uint64_t cached = 0;  // views served from the cache
			std::uint64_t resolved = 0;
			std::uint64_t retired = 0;     // entries dropped with their slot
			std::uint64_t versioned = 0;   // VersionMaterialBindings
			std::uint64_t followed = 0;    // pinless: resolved again for a moved view (FollowRelocatedTextures)
			std::uint64_t superseded = 0;  // pinless: a move superseded the import meanwhile, so asked again
		};
		struct Work
		{
			std::uint64_t sealed = 0;          // owner blocks (GpuTextures::Seal)
			std::uint64_t sealShared = 0;      // blocks shared with another slot of the material
			std::uint64_t waitersDeduped = 0;  // a slot already waiting on the view
		};

		// A slot whose new views are still requested keeps its whole previous binding.
		std::vector<std::uint8_t> held;
		// A held slot's answers so far, so the cache does not let them go before it switches.
		ankerl::unordered_dense::map<std::uint32_t, std::vector<std::shared_ptr<const void>>> heldAnswers;
		std::vector<std::uint32_t> changed;
		std::vector<std::uint8_t> changedMark;
		ankerl::unordered_dense::map<ID3D11ShaderResourceView*, std::vector<std::uint32_t>> inFlight;
		ankerl::unordered_dense::set<std::pair<ID3D11ShaderResourceView*, std::uint32_t>> waiting;
		// A material's passes name the same textures, so its slots can share one block. Swept as it grows.
		ankerl::unordered_dense::map<const void*, std::weak_ptr<const Lookups::MaterialOwners>> sealed;
		std::size_t sealedSweep = 0;
		ankerl::unordered_dense::map<ID3D11ShaderResourceView*, Cached> cache;
		std::size_t cacheSweep = 0;
		// Rejections included.
		ankerl::unordered_dense::map<ID3D11ShaderResourceView*, DCLF::GpuTextures::Binding> arrived;
		// The used slots at the last pass. A slot set since then is resolved.
		std::vector<std::uint64_t> usedSeen;
		LogCursor cursor;
		std::uint64_t relocationCursor = 0;                            // into GpuTextures::RelocatedViews
		std::uint64_t cookie = 1;                                      // of the requests since the last reset
		DCLF::GpuTextures::Replies replies{ &WakeSceneTextureReply };  // an answer wakes the scene pump
		/** @brief Waits for a height map's bounds, and is drawn meanwhile. */
		struct HeightWaiter
		{
			std::shared_ptr<const DCLF::HeightBounds::Pyramid> pyramid;
			ankerl::unordered_dense::set<std::uint32_t> slots;
		};
		ankerl::unordered_dense::map<const DCLF::HeightBounds::Pyramid*, HeightWaiter> heightWaiters;
		DCLF::HeightBounds::Replies heightReplies{ &WakeSceneTextureReply };
		std::uint32_t heightSerial = 0;  // HeightBounds::WantedSerial of the last pass
		Stats stats;
		Work work;

		void MarkChanged(std::uint32_t a_slot)
		{
			if (changedMark.size() <= a_slot)
				changedMark.resize(std::size_t(a_slot) + 1, 0);
			if (!changedMark[a_slot]) {
				changedMark[a_slot] = 1;
				changed.push_back(a_slot);
			}
		}
	};
}
