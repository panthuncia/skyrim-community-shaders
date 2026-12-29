#include "Snapshot/StealthLights.h"

#include "EnginePorts/CodeCheck.h"
#include "RenderGraph/Fatal.h"
#include "Snapshot/Retire.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace Snapshot::StealthLights
{
	namespace
	{
		// SE 247774, AE 198129.
		constexpr float kThird = 1.0f / 3.0f;
		// The attach walk skips a light whose NiLight fade is at or below this (AE 187053: 0.05).
		constexpr float kAttachMinFade = 0.05f;
		// The player branch's mask has one bit per shadow light.
		constexpr std::uint32_t kMaskBits = 32;

		bool installed = false;

		/** @brief NPC calls come from AI job threads, so each counter is atomic. */
		struct Stats
		{
			std::atomic<std::uint64_t> playerCalls{ 0 }, npcCalls{ 0 }, npcNoGeometry{ 0 }, pending{ 0 };
			std::atomic<float> lastPlayer{ 0.0f };
		};
		Stats stats;

		/** @brief The lights ProcessQueuedLights (SE 99701, AE 106335) would leave in a ShadowSceneNode. */
		struct Membership
		{
			std::vector<RE::NiPointer<RE::BSLight>> active, shadow;
			bool pending = false;  // the queues were not empty
		};

		/**
		* @brief Queued adds join their list unless their NiLight is already there, queued removes leave it, then lights whose NiLight is gone or
		* held only by the light drop out of the active list.
		*/
		void BuildMembership(RE::ShadowSceneNode* a_node, Membership& a_out)
		{
			auto& data = a_node->GetRuntimeData();
			a_out.active.clear();
			a_out.shadow.clear();
			RE::BSSpinLockGuard guard(data.lightQueueLock);
			for (const auto& light : data.activeLights)
				if (light)
					a_out.active.emplace_back(light.get());
			for (const auto& light : data.activeShadowLights)
				if (light)
					a_out.shadow.emplace_back(light.get());
			a_out.pending = !data.lightQueueAdd.empty() || !data.lightQueueRemove.empty();
			for (const auto& added : data.lightQueueAdd) {
				if (!added)
					continue;
				auto& list = added->IsShadowLight() ? a_out.shadow : a_out.active;
				if (std::ranges::none_of(list, [&](const auto& a_light) { return a_light->light.get() == added->light.get(); }))
					list.emplace_back(added.get());
			}
			for (const auto& removed : data.lightQueueRemove) {
				if (!removed)
					continue;
				auto& list = removed->IsShadowLight() ? a_out.shadow : a_out.active;
				if (const auto it = std::ranges::find(list, removed.get(), [](const auto& a_light) { return a_light.get(); }); it != list.end())
					list.erase(it);
			}
			if (!data.disableLightUpdate)
				std::erase_if(a_out.active, [](const RE::NiPointer<RE::BSLight>& a_light) {
					const auto* niLight = a_light->light.get();
					return !niLight || niLight->GetRefCount() == 1;
				});
		}

		/** @brief BSLight's luminance at a point (SE 101303, AE 108292); 0 for the excluded NiLight. */
		float Luminance(RE::BSLight* a_light, const RE::NiPoint3* a_point, RE::NiLight* a_exclude)
		{
			using func_t = float (*)(RE::BSLight*, const RE::NiPoint3*, RE::NiLight*);
			static REL::Relocation<func_t> func{ REL::RelocationID(101303, 108292) };
			return func(a_light, a_point, a_exclude);
		}

		/** @brief Whether a shadow light reaches the point unblocked (SE 41661, AE 42744: a pick from the light). */
		bool LightReaches(RE::BSLight* a_light, RE::Actor* a_actor, const RE::NiPoint3* a_point)
		{
			using func_t = bool (*)(void*, RE::BSLight*, RE::Actor*, const RE::NiPoint3*);
			static REL::Relocation<func_t> func{ REL::RelocationID(41661, 42744) };
			static REL::Relocation<void**> context{ REL::RelocationID(518074, 404596) };
			return func(*context, a_light, a_actor, a_point);
		}

		thread_local Membership t_membership;
		thread_local RE::Actor* t_actor = nullptr;

		/** @brief The main thread may have removed a light meanwhile: its last reference goes to the engine lane, as an AI job must not run its destructor. */
		struct MembershipScope
		{
			Membership& m = t_membership;
			~MembershipScope()
			{
				for (auto* lights : { &m.active, &m.shadow }) {
					for (auto& light : *lights)
						Retire::Release(std::move(light));
					lights->clear();
				}
			}
		};

		/** @brief CalculateLightValue's LOS location call (SE 38900, AE 39946), the one place the actor is in hand before the NPC sum. */
		struct LosLocation
		{
			static RE::NiPoint3* thunk(RE::Actor* a_actor, RE::NiPoint3* a_out, std::uint32_t a_location)
			{
				t_actor = a_actor;
				return func(a_actor, a_out, a_location);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief The caller's mask loop over the engine's shadow lights. PlayerSum builds the mask over CS's membership instead. */
		struct SkipEngineMaskPick
		{
			static bool thunk(void*, RE::BSLight*, RE::Actor*, const RE::NiPoint3*) { return true; }
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/**
		* @brief ShadowSceneNode::GetLuminanceAtPoint (SE 99725, AE 106362) over CS's membership: the active lights, the shadow lights that
		* reach the player, then the sun light's ambient and diffuse terms.
		*/
		struct PlayerSum
		{
			static float thunk(RE::ShadowSceneNode* a_node, const RE::NiPoint3* a_point, std::int32_t* a_count, float* a_ambient, float* a_sun,
				RE::NiLight* a_exclude, [[maybe_unused]] std::uint32_t a_engineMask)
			{
				MembershipScope scope;
				auto& m = scope.m;
				BuildMembership(a_node, m);
				auto* player = RE::PlayerCharacter::GetSingleton();
				std::uint32_t reaches = ~0u;
				for (std::uint32_t i = 0; i < m.shadow.size() && i < kMaskBits; ++i)
					if (!LightReaches(m.shadow[i].get(), player, a_point))
						reaches &= ~(1u << i);
				float sum = 0.0f;
				for (const auto& light : m.active) {
					sum += Luminance(light.get(), a_point, a_exclude);
					*a_count += sum > 0.0f ? 1 : 0;
				}
				for (std::uint32_t i = 0; i < m.shadow.size() && i < kMaskBits; ++i) {
					if (!((reaches >> i) & 1))
						continue;
					sum += Luminance(m.shadow[i].get(), a_point, a_exclude);
					*a_count += sum > 0.0f ? 1 : 0;
				}
				*a_ambient = *a_sun = 0.0f;
				if (const auto* sunLight = a_node->GetRuntimeData().sunLight; sunLight && sunLight->light) {
					const auto& sun = sunLight->light->GetLightRuntimeData();
					*a_ambient = (sun.ambient.red + sun.ambient.green + sun.ambient.blue) * kThird;
					*a_sun = (sun.diffuse.red + sun.diffuse.green + sun.diffuse.blue) * sun.fade * kThird;
				}
				stats.playerCalls.fetch_add(1, std::memory_order_relaxed);
				if (m.pending)
					stats.pending.fetch_add(1, std::memory_order_relaxed);
				stats.lastPlayer.store(sum, std::memory_order_relaxed);
				return sum;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief The third-person geometry that carries the process's lighting property. */
		RE::BSGeometry* SkinGeometry(RE::Actor* a_actor, const RE::BSShaderProperty* a_property)
		{
			auto* root = a_actor ? a_actor->Get3D(false) : nullptr;
			RE::BSGeometry* found = nullptr;
			if (root)
				RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* a_geometry) {
					if (a_geometry->GetGeometryRuntimeData().shaderProperty.get() != a_property)
						return RE::BSVisit::BSVisitControl::kContinue;
					found = a_geometry;
					return RE::BSVisit::BSVisitControl::kStop;
				});
			return found;
		}

		/** @brief Whether the attach walk would give the light to geometry with this bound. */
		bool Reaches(RE::BSLight* a_light, const RE::NiBound& a_bound)
		{
			const auto* niLight = a_light->light.get();
			if (!niLight || niLight->GetFlags().any(RE::NiAVObject::Flag::kHidden))
				return false;
			const auto& data = niLight->GetLightRuntimeData();
			if (data.fade <= kAttachMinFade)
				return false;
			const auto d = niLight->world.translate - a_bound.center;
			const float reach = data.radius.x + a_bound.radius;
			return d.x * d.x + d.y * d.y + d.z * d.z <= reach * reach;
		}

		/**
		* @brief The NPC sum (SE 100989, AE 107776) over the active lights that reach the NPC's skin geometry, as the attach walk would assign
		* them (no portal test). Shadow lights are never in geometry light lists.
		*/
		struct NpcSum
		{
			static float thunk([[maybe_unused]] RE::BSShaderPropertyLightData* a_list, const RE::NiPoint3* a_point, RE::NiLight* a_exclude,
				[[maybe_unused]] std::uint32_t a_first)
			{
				auto* node = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
				auto* actor = std::exchange(t_actor, nullptr);
				auto* process = actor ? actor->GetMiddleHighProcess() : nullptr;
				auto* geometry = process ? SkinGeometry(actor, process->lightingProperty.get()) : nullptr;
				stats.npcCalls.fetch_add(1, std::memory_order_relaxed);
				if (!node || !geometry) {
					stats.npcNoGeometry.fetch_add(1, std::memory_order_relaxed);
					return 0.0f;
				}
				MembershipScope scope;
				BuildMembership(node, scope.m);
				float sum = 0.0f;
				for (const auto& light : scope.m.active)
					if (Reaches(light.get(), geometry->worldBound))
						sum += Luminance(light.get(), a_point, a_exclude);
				return sum;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief A call CS's thunk replaces, whether the engine's a_target or another plugin's hook (logged once). */
		void RequireReplacedCall(const char* a_what, std::uintptr_t a_site, std::uintptr_t a_target)
		{
			RenderGraph::Engine::CodeCheck::RequireSkippingCall("stealth lights", a_what, a_site, a_target, "while CS draws the game", "does not run there");
		}
	}

	void InstallHooks()
	{
		const auto calculate = REL::RelocationID(38900, 39946).address();
		const auto los = calculate + 0x123;
		const auto maskPick = calculate + REL::Relocate(0x161, 0x16B);
		const auto player = calculate + REL::Relocate(0x1C9, 0x1D3);
		const auto npc = calculate + REL::Relocate(0x247, 0x25C);
		RenderGraph::Engine::CodeCheck::RequireChainedCall("stealth lights", "CalculateLightValue's LOS location call", los, REL::RelocationID(36755, 37771).address());
		RequireReplacedCall("CalculateLightValue's shadow light pick", maskPick, REL::RelocationID(41661, 42744).address());
		RequireReplacedCall("CalculateLightValue's player light sum", player, REL::RelocationID(99725, 106362).address());
		RequireReplacedCall("CalculateLightValue's NPC light sum", npc, REL::RelocationID(100989, 107776).address());
		stl::write_thunk_call<LosLocation>(los);
		stl::write_thunk_call<SkipEngineMaskPick>(maskPick);
		stl::write_thunk_call<PlayerSum>(player);
		stl::write_thunk_call<NpcSum>(npc);
		installed = true;
		logger::info("[Snapshot] stealth light level: the player's and NPCs' light sums use CS's light membership");
	}

	std::string TakeStatsLine()
	{
		if (!installed)
			return {};
		const auto take = [](std::atomic<std::uint64_t>& a_counter) { return a_counter.exchange(0, std::memory_order_relaxed); };
		const auto playerCalls = take(stats.playerCalls);
		const auto pending = take(stats.pending);
		const auto npcCalls = take(stats.npcCalls);
		const auto npcNoGeometry = take(stats.npcNoGeometry);
		return fmt::format("stealth light level {} player sums ({} with queued lights counted early, last {:.4f}), {} NPC sums ({} without skin geometry)",
			playerCalls, pending, stats.lastPlayer.exchange(0.0f, std::memory_order_relaxed), npcCalls, npcNoGeometry);
	}
}
