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
		 * @brief AE 105493, called from the cell attach, sets a node's fade, snap radius and last visible frame, so its root is seeded again. The
		 * attach already wakes the pass.
		 */
		RenderGraph::Frame::EventQueue<const void*> fadeSnapEvents;

		/** @brief Actor::SetAlpha (vfunc 0xE1) writes the actor root's fadeAmount every frame of a fade-in, so the next pass takes them without a wake. */
		RenderGraph::Frame::EventQueue<const void*> fadeAmountEvents;

		// Nodes whose fade was stored straight, by a reported write or a snap. The simulation lane pushes them before the main thread's next
		// step begins with the write-back.
		RenderGraph::Frame::EventQueue<const void*> storedFadeEvents;
		// Main thread. The generation seeded since, or 0. An entry goes with that state's first report.
		ankerl::unordered_dense::map<const void*, std::uint32_t> storedFades;

		void TakeStoredFades()
		{
			// Not at the store: nothing may keep the writer tables for its thread.
			storedFadeEvents.Drain([](const void* a_node) {
				if (FadeWrittenByDclf(a_node))
					storedFades.insert_or_assign(a_node, 0u);
			});
		}

		/**
		 * @brief A fade stored on the node and reported (NotifyWritten). The root is seeded from the node again, or its state would step on from its
		 * own value.
		 */
		void OnFadeWritten(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			const auto& written = *reinterpret_cast<const SWF_WrittenEvent*>(a_event);
			// A material is no NiObject, and comes without this field.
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

		// The attach writes the fade statics before the snap, so this update carries them too.
		void OnFadeSnap(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			if (auto* node = SceneWriter::Arg<RE::NiAVObject*>(a_event, 0)) {
				// A report from before the snap may still be on its way to the node.
				storedFadeEvents.Push(node);
				ChangeOrder::Push(
					[&] {
						if (netimmerse_cast<RE::BSFadeNode*>(node))
							Extensions::PushNodeUpdate(node, Scene::kFadeStatics | Scene::kFadeState);
					},
					[&] { fadeSnapEvents.Push(node); });
			}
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
		 * @brief A LOD type stored on a placed node. A disable with a fade sets type 9, which is past any fade distance, and the engine removes the
		 * 3D once currentFade reaches 0.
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

		/** @brief Disable and Enable, by Papyrus and the console, store the type inline. a_argument is the reference's place in the call. */
		template <std::uint32_t a_argument>
		void OnReferenceFade(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			if (auto* reference = SceneWriter::Arg<RE::TESObjectREFR*>(a_event, a_argument))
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
		// Snaps apply before amounts.
		a_snaps = a_context.RegisterEngineChannel({ .name = "fade snaps",
			.kind = Api::ChannelKind::Keys,
			.apply = Api::ChannelApply::BeforeStructural,
			.drain = [](Api::KeySink& a_sink) -> std::size_t { return fadeSnapEvents.Drain(a_sink); } });
		a_amounts = a_context.RegisterEngineChannel({ .name = "fade amounts",
			.kind = Api::ChannelKind::Keys,
			.apply = Api::ChannelApply::BeforeStructural,
			.drain = [](Api::KeySink& a_sink) -> std::size_t { return fadeAmountEvents.Drain(a_sink); },
			.push = &PushFadeAmount });
	}

	void InstallEarlyHooks()
	{
		// The entry ownership will not install without NoteRootStatesInstalled.
		SceneWriter::FollowCall(SWF_HOOK_FADE_SNAP, &OnFadeSnap, SWF_PHASE_POST);
		SceneWriter::Follow(SWF_EVENT_WRITTEN, &OnFadeWritten);
		SceneWriter::FollowCall(SWF_HOOK_FADE_SET_LOD_TYPE, &OnFadeLodType, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_REFERENCE_DISABLE, &OnReferenceFade<0>, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_REFERENCE_ENABLE, &OnReferenceFade<0>, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_DISABLE_COMMAND, &OnReferenceFade<2>, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_ENABLE_COMMAND, &OnReferenceFade<2>, SWF_PHASE_POST);
		Extensions::NoteRootStatesInstalled();
	}
}
