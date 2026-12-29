#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Features/DrawcallLimitFix/Features/Portals/PortalViews.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RE/N/NiFrustum.h"
#include "RE/N/NiTransform.h"

namespace RE
{
	class BSLight;
	class BSShadowLight;
}

namespace DCLF
{
	/** @brief What a scene frame's selections kept. */
	struct LightSelectionFrame
	{
		struct Selected
		{
			const RE::BSShadowLight* light = nullptr;
			std::uint32_t slot = 0;                  // shadowLightsAccum slot.
			std::uint32_t maskIndex = 0;             // +0x520
			Portals::ContextHold portalContext;      // An owned snapshot, never the walk's scratch.
			std::uint32_t portalContextIndex = ~0u;  // Entry in portalContexts, or ~0u without a strict context.
			std::uint32_t portalWalk = 0;            // PortalViews::LightWalk
			std::uint32_t order = 0;                 // The light's index in activeShadowLights.
			bool seen = true;                        // The game camera sees it (a candidate may be kept unseen).
		};
		/** @brief A light kept by any selection of the frame. A frame can select more than once, and the atlas holds every selection's contexts. */
		struct FrameLight
		{
			const RE::BSShadowLight* light = nullptr;
			Portals::ContextHold portalContext;
			std::uint32_t portalContextIndex = ~0u;
			std::uint32_t portalWalk = 0;
		};

		std::uint32_t sceneFrame = ~0u;
		std::uint32_t selections = 0;         // Selections this frame. locals holds the last one's.
		std::vector<FrameLight> frameLights;  // In first-kept order.
		const FrameLight* LightOf(const RE::BSShadowLight* a_light) const
		{
			for (const auto& entry : frameLights)
				if (entry.light == a_light)
					return &entry;
			return nullptr;
		}
		const RE::BSShadowLight* sun = nullptr;  // Null when the sun does not draw.
		std::uint32_t sunSlots = 0;
		std::vector<Selected> locals;                 // The candidates after the sun.
		std::vector<const RE::BSShadowLight*> slots;  // shadowLightsAccum. Null marks a slot a light took but did not fill.
		std::vector<const RE::BSShadowLight*> focusHosts;
		std::uint32_t focusCount = 0;               // At most 4.
		std::vector<std::uint32_t> portalContexts;  // The camera's context, then frameLights' strict contexts.
		// CS_DCLF_STATS: the spot lights the candidates' cap left out, with their cameras.
		struct MissedSpot
		{
			const RE::BSShadowLight* light = nullptr;  // a key
			RE::NiTransform world;
			RE::NiFrustum frustum;
		};
		std::vector<MissedSpot> missedSpots;
		// Failed their own tests or share no room with the camera. Light Limit Fix's rotation leaves them out.
		std::vector<const RE::BSShadowLight*> refused;
		bool valid = false;
	};

	/**
	 * @brief Which shadow lights draw, in place of CalculateActiveShadowCasterLights (AE 107137). Game half.
	 *
	 * The engine keeps at most four lights, the sun first, each visible and sharing a room with the camera by its last portal walk. This
	 * walks the portals itself, and doesn't test against the game half's camera, because a render draws with its own (late look, the
	 * presentation blend). It keeps up to LocalShadowCandidates::kMax lights that pass their own tests and the room test: the ones the
	 * game camera sees first, then the rest by how near they are to its view. Each render then picks from them (LightSet.cpp, PickLights).
	 *
	 * While Light Limit Fix's local shadow cache is on, its caster rotation orders both steps, so that every light's map reaches the cache
	 * over a few frames.
	 */
	class LightSelection
	{
	public:
		using Frame = LightSelectionFrame;
		using Selected = Frame::Selected;
		using FrameLight = Frame::FrameLight;

		/** @brief The most lights a render keeps, with the sun: the shadow mask's four channels. */
		static constexpr std::uint32_t kMaxLights = 4;

		static LightSelection& Get();
		/** @brief Selects the frame's candidates and releases the other lights. The engine's per-light bookkeeping is in Features/Shadows/Native. */
		void Select();

		/** @brief This frame's selection, or null before Select ran. The render side gets its light set's copy, whatever a_sceneFrame. */
		const Frame* Current(std::uint32_t a_sceneFrame) const;
		/** @brief A copy of the selection's frame for the render side, or null. */
		std::shared_ptr<const Frame> CopyFrame() const { return frame.valid ? std::make_shared<const Frame>(frame) : nullptr; }

		/**
		 * @brief After Select: the rooms the walk of a kept portal-strict light reached, empty for any other light. They can be more than the
		 * engine's list (BSLight::rooms), which follows the light's radius of the moment.
		 */
		std::span<const void* const> StrictRooms(const RE::BSLight* a_light) const;

	private:
		LightSelection() = default;
		bool SharesRoomWithCamera(const RE::BSShadowLight* a_light);
		static void TellKeptLights(const Frame& a_frame);
		/** @brief CS_DCLF_PORTAL_DUMP: logs the engine's light rooms against DCLF's walk. */
		void ProbeLightRooms();
		/** @brief A shadow light the selection weighed, for the capture's portal history. The verdict says why it was kept or not. */
		struct Candidate
		{
			const RE::BSShadowLight* light = nullptr;
			const char* verdict = "";
			bool walked = false;  // the room test walked it this selection
			bool kept = false;
			std::uint32_t slot = 0;
			std::uint32_t order = 0;  // its index in activeShadowLights
		};
		/** @brief Notes every candidate and the plain strict lights whose rooms changed in the portal history. */
		void NoteHistory(const std::vector<Candidate>& a_candidates);
		/** @brief Notes each shadow light's first selection in a graph in the portal history. */
		void NoteFirstSeen(const RE::BSTArray<RE::NiPointer<RE::BSShadowLight>>& a_lights);
		struct FirstSeen
		{
			const void* graph = nullptr;
			std::unordered_set<const void*> lights;
		};
		FirstSeen firstSeen;

		Frame frame;
		// A light not walked this frame keeps its last entry.
		std::unordered_map<const RE::BSShadowLight*, PortalViews::LightRooms> lightRooms;
		std::unordered_map<const RE::BSShadowLight*, bool> roomVerdicts;
		// DCLF's copy of +0x558 per light, and last frame's focus host (AE 415267).
		std::unordered_map<const RE::BSShadowLight*, bool> focusFlags;
		const RE::BSShadowLight* lastFocusHost = nullptr;
	};
}
