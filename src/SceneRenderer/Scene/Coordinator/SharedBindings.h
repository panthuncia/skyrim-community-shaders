#pragma once

// Scene lane only, except the replies queue, which the import lane fills.

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include <d3d11.h>
#include <winrt/base.h>

#include <ankerl/unordered_dense.h>

#include "EnginePorts/Textures/GpuTextures.h"
#include "SceneRenderer/Scene/Model/Lookups.h"
#include "SceneRenderer/Scene/SceneWake.h"

namespace SceneRenderer
{
	/**
	 * @brief The texture bindings that records and pipelines share: projected textures, technique shadow masks and shadow textures. Answers
	 * arrive as events in `replies` for the next pass. The entries live in the lookups. This holds only what is not published.
	 */
	struct SharedBindings
	{
		enum Kind : std::uint32_t
		{
			kProjected,
			kMask,
			kShadow,
			kKinds
		};
		static constexpr std::array<const char*, kKinds> kKindNames{ "projected", "shadow masks", "shadow textures" };

		/** @brief As a native ProjectedUV draw bound them. */
		struct ProjectedCapture
		{
			std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 4> views;
		};
		struct Cached
		{
			std::weak_ptr<const void> owner;
			std::uint32_t index = Lookups::kNone;
		};
		struct Mask
		{
			bool wanted = false;   // the technique binds one
			bool settled = false;  // answered, or binds none. A rejected engine target is not retried
			bool listed = false;   // on `dirty`
		};
		/** @brief An answer stands until the view's import is superseded or a rejected texture loads after all. */
		struct ShadowTexture
		{
			bool pending = true;
		};
		struct Stats
		{
			std::array<std::uint64_t, kKinds> requested{};  // by the first kind that asked
			std::array<std::uint64_t, kKinds> answered{};   // drained, by every kind that waited on the view
			std::array<std::uint64_t, kKinds> rejected{};
			std::array<std::uint64_t, kKinds> cached{};  // served from a kept answer
			std::uint64_t stale = 0;                     // answers to a request made before a reset
			std::uint64_t shadowAdded = 0, shadowRemoved = 0;
			std::uint64_t projectedCaptures = 0;  // new ones taken
			std::uint64_t masksHeld = 0;          // kept while its new view is asked for
			std::uint64_t masksUnheld = 0;        // not the frame's mask (FrameGlobals::shadowMaskHeld), so asked for unheld
			std::uint64_t fixedPublished = 0;     // new ones taken
			std::uint64_t writtenShared = 0, writtenMasks = 0, writtenShadow = 0;
		};

		std::shared_ptr<const ProjectedCapture> projectedSeen;  // the last seen
		std::uint32_t projectedPending = 0;                     // a bit per texture asked for
		std::shared_ptr<const DCLF::GpuTextures::FixedBindings> fixed;
		bool sharedChanged = false;  // since the binding block was sealed
		std::vector<Mask> masks;
		// The masks to look up this pass, each once.
		std::vector<std::uint32_t> dirty;
		std::vector<std::uint64_t> usedSeen;       // the used pipelines at the last pass
		std::vector<std::uint32_t> techniqueSeen;  // each technique row's bindingVersion then
		std::uint64_t relocationCursor = 0;        // into GpuTextures::RelocatedViews
		void MarkMask(std::uint32_t a_slot)
		{
			if (masks.size() <= a_slot)
				masks.resize(std::size_t(a_slot) + 1);
			if (!masks[a_slot].listed) {
				masks[a_slot].listed = true;
				dirty.push_back(a_slot);
			}
		}
		struct Work
		{
			std::uint64_t masksChecked = 0, masksResolved = 0, maskSweeps = 0;
		} work;
		ankerl::unordered_dense::map<ID3D11ShaderResourceView*, ShadowTexture> shadowTextures;
		std::uint32_t shadowPending = 0;
		// With a bit per Kind that waits on it.
		ankerl::unordered_dense::map<ID3D11ShaderResourceView*, std::uint32_t> inFlight;
		ankerl::unordered_dense::map<ID3D11ShaderResourceView*, Cached> cache;
		std::size_t cacheSweep = 0;
		// Rejections included.
		ankerl::unordered_dense::map<ID3D11ShaderResourceView*, DCLF::GpuTextures::Binding> arrived;
		std::uint64_t cookie = 1;                                      // of the requests since the last reset
		DCLF::GpuTextures::Replies replies{ &WakeSceneTextureReply };  // an answer wakes the scene pump
		Stats stats;
	};
}
