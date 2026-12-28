// Engine events that change fade roots: placement snaps, and fadeAmount and LOD type writes. Each feeds a key-only engine channel.

#include "Features/DrawcallLimitFix/Features/Fades/FadesInternal.h"

#include "Features/DrawcallLimitFix/Features/Fades/FadeNodeFields.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadeRoots.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadeWriters.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/Async/EventQueue.h"
#include "RenderGraph/Fatal.h"
#include "SceneRenderer/EngineAccess/Capture/ChangeOrder.h"
#include "SceneRenderer/EngineAccess/Capture/SceneEvents.h"  // kFadeStatics, kFadeState
#include "SceneRenderer/EngineAccess/Capture/SceneWriter.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/Extensions/EngineEvents.h"
#include "SceneRenderer/Extensions/NodeCaptures.h"
#include "SceneRenderer/Extensions/RootStates.h"
#include "Snapshot/EngineReads.h"

#include <ankerl/unordered_dense.h>

namespace DCLF::Features::Fades
{
	namespace
	{
		/**
		 * @brief Placement snaps. AE 105493, called from the cell attach, sets a fade node's fade, snap radius and last visible frame.
		 * A root listed before its snap must be reseeded from the node.
		 */
		// No wake needed, because the snap's cell attach already wakes the pass.
		RenderGraph::Frame::EventQueue<const void*> fadeSnapEvents;

		/**
		 * @brief Actor::SetAlpha (vfunc 0xE1) writes the actor root's fadeAmount at +0x100 every frame of an actor fade-in.
		 * Without these events an actor listed mid-fade would keep that alpha.
		 */
		// No wake needed, because a fade writes every frame and the next pass takes them.
		RenderGraph::Frame::EventQueue<const void*> fadeAmountEvents;

		// Nodes whose fade was stored straight, by a reported write or a placement snap. The update that stores them runs on the
		// simulation lane, before the main thread's next step begins with the write-back.
		RenderGraph::Frame::EventQueue<const void*> storedFadeEvents;
		// Main thread only: the generation seeded since, 0 for none yet. An entry goes with the first report of that state.
		ankerl::unordered_dense::map<const void*, std::uint32_t> storedFades;

		void TakeStoredFades()
		{
			// Looked up here and not at the store, whose thread can be one that nothing keeps the writer tables for.
			storedFadeEvents.Drain([](const void* a_node) {
				if (FadeWrittenByDclf(a_node))
					storedFades.insert_or_assign(a_node, 0u);
			});
		}

		/**
		 * @brief A fade stored straight on the node and reported (NotifyWritten). The GPU's state would step on from its own value, so
		 * the root is seeded from the node again, as after a placement snap.
		 */
		void OnFadeWritten(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			const auto& written = *reinterpret_cast<const SWF_WrittenEvent*>(a_event);
			// A material is no NiObject, and is reported without this field.
			if (!written.object || !(written.fields & SWF_FIELD_FADE))
				return;
			auto* object = netimmerse_cast<RE::NiAVObject*>(static_cast<RE::NiObject*>(written.object));  // lifetime-ok: the writer reports it while it holds it
			auto* node = object ? object->AsFadeNode() : nullptr;
			if (!node)
				return;
			storedFadeEvents.Push(node);
			ChangeOrder::Push([&] { Extensions::PushNodeUpdate(node, Scene::kFadeStatics | Scene::kFadeState | Api::kNodeFieldFadeAmount); }, [&] { fadeSnapEvents.Push(node); });
			Extensions::WakeChannel(Scene::FadeSnapsChannelId());
		}

		// The cell attach writes the fade statics before calling the snap, so this update carries them too.
		void OnFadeSnap(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			if (auto* node = SceneWriter::Arg<RE::NiAVObject*>(a_event, 0)) {
				// A report from before the snap may still be on its way to the node, which the new seed is read from.
				storedFadeEvents.Push(node);
				ChangeOrder::Push(
					[&] {
						if (netimmerse_cast<RE::BSFadeNode*>(node))
							Extensions::PushNodeUpdate(node, Scene::kFadeStatics | Scene::kFadeState);
					},
					[&] { fadeSnapEvents.Push(node); });
			}
		}

		std::size_t DrainFadeSnaps(Api::KeySink& a_sink)
		{
			return fadeSnapEvents.Drain(a_sink);
		}

		std::size_t DrainFadeAmounts(Api::KeySink& a_sink)
		{
			return fadeAmountEvents.Drain(a_sink);
		}

		void PushFadeAmount(const void* a_key)
		{
			auto* root = static_cast<RE::NiAVObject*>(const_cast<void*>(a_key));
			ChangeOrder::Push(
				[&] {
					if (root->AsFadeNode())
						Extensions::PushNodeUpdate(root, Api::kNodeFieldFadeAmount | SceneCapture::NodeRecord::kFadeType);
				},
				[&] { fadeAmountEvents.Push(a_key); });
		}

		/**
		 * @brief A LOD type stored on a node already placed. A disable with a fade sets type 9, whose divisor puts the node past any fade
		 * distance, and the engine removes the reference's 3D once currentFade reaches 0.
		 */
		void NoteFadeType(const RE::NiAVObject* a_node)
		{
			if (a_node)
				PushFadeAmount(a_node);
		}

		void OnFadeLodType(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			NoteFadeType(SceneWriter::Arg<RE::NiAVObject*>(a_event, 0));
		}

		// Papyrus Disable and Enable, which store the type inline.
		void OnReferenceFade(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			if (auto* reference = SceneWriter::Arg<RE::TESObjectREFR*>(a_event, 0))
				NoteFadeType(reference->Get3D());
		}

		// The console's.
		void OnFadeCommand(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			if (auto* reference = SceneWriter::Arg<RE::TESObjectREFR*>(a_event, 2))
				NoteFadeType(reference->Get3D());
		}
	}

	bool FadeStoredSince(const void* a_node, std::uint32_t a_generation)
	{
		TakeStoredFades();
		const auto it = storedFades.find(a_node);
		if (it == storedFades.end())
			return false;
		if (it->second == 0 || a_generation < it->second)
			return true;
		storedFades.erase(it);
		return false;
	}

	void NoteFadeSeeded(const void* a_node, std::uint32_t a_generation)
	{
		TakeStoredFades();
		if (const auto it = storedFades.find(a_node); it != storedFades.end())
			it->second = a_generation;
	}

	void RecheckFadeAmount(RE::NiAVObject* a_node)
	{
		if (a_node && a_node->AsFadeNode())
			PushFadeAmount(a_node);
	}

	void RecheckPlayerFades()
	{
		struct Seen
		{
			const void* root = nullptr;  // an identity: a new root is sent whatever its amount
			float amount = 0.0f;
			bool operator==(const Seen&) const = default;
		};
		static Seen seen[2];
		auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton());
		for (const bool firstPerson : { false, true }) {
			auto* root = player ? player->Get3D(firstPerson) : nullptr;
			auto* node = root ? root->AsFadeNode() : nullptr;
			const Seen now{ node, node ? SceneRenderer::Engine::At<float>(node, FadeNodeField::kFadeAmount) : 0.0f };
			if (now == seen[firstPerson])
				continue;
			seen[firstPerson] = now;
			if (!node)
				continue;
			PushFadeAmount(node);
			// The store may be the only change of the frame.
			Extensions::WakeChannel(Scene::FadeAmountsChannelId());
		}
	}

	void RegisterEngine(Api::InstallContext& a_context, Api::EngineChannelId& a_snaps, Api::EngineChannelId& a_amounts)
	{
		// Snaps register first so they apply before amounts.
		a_snaps = a_context.RegisterEngineChannel({ .name = "fade snaps",
			.kind = Api::ChannelKind::Keys,
			.apply = Api::ChannelApply::BeforeStructural,
			.drain = &DrainFadeSnaps });
		a_amounts = a_context.RegisterEngineChannel({ .name = "fade amounts",
			.kind = Api::ChannelKind::Keys,
			.apply = Api::ChannelApply::BeforeStructural,
			.drain = &DrainFadeAmounts,
			.push = &PushFadeAmount });
	}

	void InstallEarlyHooks()
	{
		// The entry ownership will not install without NoteRootStatesInstalled.
		SceneWriter::FollowCall(SWF_HOOK_FADE_SNAP, &OnFadeSnap, SWF_PHASE_POST);
		SceneWriter::Follow(SWF_EVENT_WRITTEN, &OnFadeWritten);
		SceneWriter::FollowCall(SWF_HOOK_FADE_SET_LOD_TYPE, &OnFadeLodType, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_REFERENCE_DISABLE, &OnReferenceFade, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_REFERENCE_ENABLE, &OnReferenceFade, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_DISABLE_COMMAND, &OnFadeCommand, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_ENABLE_COMMAND, &OnFadeCommand, SWF_PHASE_POST);
		Extensions::NoteRootStatesInstalled();
	}
}
