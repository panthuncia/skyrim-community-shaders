// Local light shadows: a cache of the shadow maps drawn for shadow-casting point and spot lights.
// This file tracks the casters, orders which lights Drawcall Limit Fix draws each frame, picks the maps to copy into the cache
// and writes the per-slot data the Lighting shader reads.
// It is kept apart from LightLimitFix.cpp so the clustered light code stays readable.

#include "Features/LightLimitFix.h"
#include "LightLimitFixInternal.h"
#include "LocalShadowCandidates.h"
#include "LocalShadowsPasses.h"

#include "Features/DrawcallLimitFix/Features/Portals/Diagnostics/PortalHistory.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/LightSet.h"
#include "Features/DrawcallLimitFix/Integrations/LightLimitFix/LocalShadowViews.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Native/RenderScene.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"
#include "State.h"
#include "Utils/Logging.h"

#include <array>
#include <bit>
#include <cmath>
#include <utility>
#include <vector>

using LLFDetail::BlendedPosition;
using LLFDetail::kActorKey;
using LLFDetail::LightKey;
using LLFDetail::SyncLightTrack;

namespace
{
	struct LocalShadowRenderInfo
	{
		uint32_t engineSlice = UINT32_MAX;
		uint32_t maskIndex = LightLimitFix::NO_SHADOW_MASK_INDEX;
		int32_t renderTarget = -1;
		float biasScale = 0.0f;
		DirectX::XMFLOAT4X4 lightTransform{};
		bool parabolic = false;
		bool frustum = false;
		uint32_t maps = 0;         // shadowMapCount
		float spotFalloff = 0.0f;  // a frustum light's falloff
		// The radius the maps were drawn with. A paraboloid map stores distance / radius, so the cached lookup must divide by this
		// one: the light's radius flickers every frame, and the shadow bias is far smaller than a frame's change.
		float radius = 0.0f;
	};

	/** @brief A light's first map and what its lookup needs, from the casters' light set. False without maps. */
	bool ReadLocalShadowRenderInfo(const DCLF::Features::Shadows::Native::ShadowLight& a_light, LocalShadowRenderInfo& a_info)
	{
		using DCLF::Features::Shadows::Native::LightKind;
		if (a_light.descriptors.empty())
			return false;
		const auto& descriptor = a_light.descriptors[0];
		a_info.engineSlice = descriptor.slice;
		a_info.renderTarget = descriptor.target;
		a_info.maskIndex = a_light.maskIndex;
		a_info.biasScale = a_light.biasScale;
		static_assert(sizeof(a_info.lightTransform) == sizeof(descriptor.lightTransform));
		std::memcpy(&a_info.lightTransform, descriptor.lightTransform.data(), sizeof(a_info.lightTransform));
		a_info.parabolic = a_light.kind == LightKind::Parabolic;
		a_info.frustum = a_light.kind == LightKind::Frustum;
		a_info.maps = a_light.maps;
		a_info.spotFalloff = a_light.spotFalloff;
		// Read with the maps' draws (PrepareLightMaps), not with the snapshot's caster inputs.
		a_info.radius = a_light.hasNiLight ? a_light.radius : 0.0f;
		return true;
	}

	/** @brief The lookup's shadow type (LOCAL_SHADOW_TYPE_*), and a spot light's falloff. */
	std::pair<uint32_t, float> ShadowTypeOf(const LocalShadowRenderInfo& a_info)
	{
		float spotFalloff = LightLimitFix::LOCAL_SHADOW_DEFAULT_SPOT_FALLOFF;
		if (a_info.parabolic)
			return { a_info.maps == 2 ? LightLimitFix::LOCAL_SHADOW_TYPE_OMNI : LightLimitFix::LOCAL_SHADOW_TYPE_HEMISPHERE, spotFalloff };
		if (a_info.frustum && std::isfinite(a_info.spotFalloff) && a_info.spotFalloff > 0.0f)
			spotFalloff = a_info.spotFalloff;
		return { LightLimitFix::LOCAL_SHADOW_TYPE_SPOT, spotFalloff };
	}

	/** @brief A light transform, which takes world positions, made to take positions relative to a_eye. */
	float4x4 RelativeTo(const float4& a_eye, const DirectX::XMFLOAT4X4& a_transform)
	{
		float4x4 out(a_transform);
		for (int column = 0; column < 4; column++)
			out.m[3][column] = static_cast<float>(static_cast<double>(a_eye.x) * a_transform.m[0][column] + static_cast<double>(a_eye.y) * a_transform.m[1][column] + static_cast<double>(a_eye.z) * a_transform.m[2][column] + static_cast<double>(a_transform.m[3][column]));
		return out;
	}
}

uint32_t LightLimitFix::GetShadowMaskIndex(RE::BSShadowLight* a_shadowLight)
{
	return a_shadowLight ? a_shadowLight->GetRuntimeData().maskIndex : NO_SHADOW_MASK_INDEX;
}

bool LightLimitFix::IsShadowMapRendered(RE::ShadowSceneNode* a_shadowSceneNode, RE::BSShadowLight* a_shadowLight)
{
	if (GetShadowMaskIndex(a_shadowLight) >= SHADOW_MASK_CHANNEL_COUNT)
		return false;
	// RemoveLight nulls a light's accumulator entries without resetting maskIndex, so a re-added light keeps a stale channel.
	const auto& accumulated = a_shadowSceneNode->GetRuntimeData().shadowLightsAccum;
	return std::find(accumulated.begin(), accumulated.end(), a_shadowLight) != accumulated.end();
}

void LightLimitFix::AssignShadowMask(LightData& a_light, uint32_t a_maskIndex)
{
	if (a_maskIndex < SHADOW_MASK_CHANNEL_COUNT) {
		a_light.shadowMaskIndex = a_maskIndex;
		a_light.lightFlags.set(LightFlags::Shadow);
	}
}

LightLimitFix::LocalShadowCaster* LightLimitFix::FindLocalShadowCaster(RE::BSShadowLight* a_light)
{
	if (auto it = localShadowCasterLookup.find(a_light); it != localShadowCasterLookup.end() && it->second < localShadowCasters.size())
		return &localShadowCasters[it->second];
	return nullptr;
}

const LightLimitFix::LocalShadowCaster* LightLimitFix::FindCachedLocalShadow(RE::BSShadowLight* a_light)
{
	const auto* caster = IsLocalShadowCacheActive() ? FindLocalShadowCaster(a_light) : nullptr;
	return caster && caster->slice >= 0 && caster->lastRenderedFrame != 0 ? caster : nullptr;
}

bool LightLimitFix::LitFromLocalShadowCache(const RE::BSShadowLight* a_light)
{
	return !settings.EnableLightsVisualisation && FindCachedLocalShadow(const_cast<RE::BSShadowLight*>(a_light)) != nullptr;
}

bool LightLimitFix::TrackLocalShadowCasters()
{
	if (!loaded || !localShadowsAtStartup)
		return false;

	FollowLocalShadowGraph();
	if (!IsLocalShadowCacheActive())
		return false;

	// The inputs the game half took, with the render frame's camera: the snapshot's, turned by late look.
	const auto& prepared = RenderGraph::Engine::Native::Scene::Current();
	if (!prepared.valid || !prepared.pointLights || !prepared.pointLights->casterInputs)
		return false;
	// The lights and actors where they are drawn this render, so the caster selection follows the drawn scene.
	const bool blendInputs = SyncLightTrack(*prepared.pointLights);
	// A repeated snapshot keeps the actors' last steps.
	const bool stepped = Snapshot::Advanced(localShadowActorTick);
	if (stepped) {
		localShadowStep++;
		localShadowStepSeconds = std::clamp(Snapshot::GameStep(), 0.0f, LOCAL_SHADOW_MAX_FRAME_TIME);
	}
	const auto& view = Snapshot::FrameCamera::View();
	const bool hasCamera = view.valid;
	RE::NiTransform cameraWorld;
	if (hasCamera) {
		cameraWorld.rotate = view.rotation;
		cameraWorld.translate = view.position;
		cameraWorld.scale = 1.0f;
	}

	ZoneScoped;

	localShadowFrame++;
	const uint32_t frame = localShadowFrame;

	if (frame == 1) {
		auto eyePosition = Snapshot::FrameCamera::Main().GetCameraPosAdjust();
		localShadowCameraPosition = { eyePosition.x, eyePosition.y, eyePosition.z };
	}

	localShadowActors.clear();
	localShadowActorHistoryNext.clear();
	for (const auto& actor : prepared.pointLights->actors) {
		// The speed is the captured positions' (a step's travel); the place is where the body is drawn.
		float speed = 0.0f;
		if (auto it = localShadowActorHistory.find(actor.formID); it != localShadowActorHistory.end())
			speed = stepped ? std::min(it->second.position.GetDistance(actor.position), LOCAL_SHADOW_ACTOR_MAX_SPEED) : it->second.speed;
		localShadowActorHistoryNext.insert_or_assign(actor.formID, LocalShadowActorStep{ actor.position, speed });
		if (actor.dead && speed < LOCAL_SHADOW_ACTOR_REST_SPEED)
			continue;
		localShadowActors.push_back({ blendInputs ? BlendedPosition(kActorKey | actor.formID, actor.position) : actor.position, speed });
	}
	std::swap(localShadowActorHistory, localShadowActorHistoryNext);

	RE::NiFrustumPlanes viewFrustum{};
	if (hasCamera) {
		Util::ComputeFrustumPlanes(viewFrustum, view.frustum, cameraWorld);
		localShadowCameraPosition = view.position;
	}

	for (const auto& entry : prepared.pointLights->shadowLights) {
		auto* light = entry.light;
		auto* niLight = entry.niLight;

		LocalShadowCaster* caster = FindLocalShadowCaster(light);
		if (!caster) {
			localShadowCasterLookup[light] = static_cast<uint32_t>(localShadowCasters.size());
			caster = &localShadowCasters.emplace_back();
			caster->light = light;
		}

		// A pinned shadow stays at the light's rest position; the light's own key holds its flicker.
		const RE::NiPoint3 position = blendInputs && !entry.pinned ? BlendedPosition(LightKey(light), entry.position) : entry.position;
		const float teleportDistance = std::max(LOCAL_SHADOW_TELEPORT_DISTANCE, entry.radius * LOCAL_SHADOW_TELEPORT_RADIUS_FRACTION);
		const bool teleported = caster->lastRenderedFrame != 0 &&
		                        caster->renderedPosition.GetSquaredDistance(position) > teleportDistance * teleportDistance;
		if (caster->niLight != niLight || teleported) {
			const int32_t slice = caster->slice;
			*caster = LocalShadowCaster{};
			caster->light = light;
			caster->slice = slice;
		}
		caster->niLight = niLight;

		caster->lastSeenFrame = frame;
		caster->position = position;
		caster->pinned = entry.pinned;
		caster->rotation = entry.rotation;
		caster->radius = entry.radius;
		caster->hidden = entry.hidden;
		if (!hasCamera || Util::IsSphereInFrustum(viewFrustum, caster->position, caster->radius))
			caster->lastOnScreenFrame = frame;

		caster->dynamic = false;
		caster->actorImportance = 0.0f;
		caster->actorSpeed = 0.0f;
		const float radiusSquared = std::max(caster->radius * caster->radius, 1.0f);
		const float actorRange = caster->radius + LOCAL_SHADOW_ACTOR_EXTENT;
		const float actorRangeSquared = actorRange * actorRange;
		for (const auto& actor : localShadowActors) {
			const float distanceSquared = actor.position.GetSquaredDistance(caster->position);
			if (distanceSquared >= actorRangeSquared)
				continue;
			caster->dynamic = true;
			caster->actorSpeed = std::max(caster->actorSpeed, actor.speed);
			const float falloff = std::clamp(1.0f - distanceSquared / radiusSquared, 0.0f, 1.0f);
			const float proximity = LOCAL_SHADOW_ACTOR_PROXIMITY_DISTANCE / std::max(actor.position.GetDistance(localShadowCameraPosition), LOCAL_SHADOW_ACTOR_PROXIMITY_DISTANCE);
			caster->actorImportance = std::max(caster->actorImportance, std::lerp(LOCAL_SHADOW_ACTOR_EDGE_WEIGHT, 1.0f, falloff) * proximity);
		}
	}

	for (size_t i = 0; i < localShadowCasters.size();) {
		auto& caster = localShadowCasters[i];
		if (caster.lastSeenFrame == frame) {
			i++;
			continue;
		}
		if (caster.slice >= 0 && static_cast<size_t>(caster.slice) < localShadowSliceOwner.size())
			localShadowSliceOwner[caster.slice] = nullptr;
		localShadowCasterLookup.erase(caster.light);
		if (i + 1 < localShadowCasters.size()) {
			caster = std::move(localShadowCasters.back());
			localShadowCasterLookup[caster.light] = static_cast<uint32_t>(i);
		}
		localShadowCasters.pop_back();
	}

	localShadowStatTracked = static_cast<uint32_t>(localShadowCasters.size());
	return true;
}

bool LightLimitFix::ScoreLocalShadowCasters(eastl::vector<uint32_t>& a_order)
{
	const uint32_t frame = localShadowFrame;

	const bool limitAdmission = !localShadowSliceOwner.empty();
	size_t admissionBudget = 0;
	bool hasFreeSlice = false;
	for (auto owner : localShadowSliceOwner) {
		auto* ownerCaster = owner ? FindLocalShadowCaster(owner) : nullptr;
		hasFreeSlice |= !ownerCaster;
		if (IsLocalShadowSliceReclaimable(ownerCaster, frame))
			admissionBudget++;
	}

	auto byScore = [&](uint32_t a_lhs, uint32_t a_rhs) {
		return localShadowCasters[a_lhs].score > localShadowCasters[a_rhs].score;
	};

	auto& order = a_order;
	static eastl::vector<uint32_t> newcomers;
	order.clear();
	newcomers.clear();
	for (uint32_t i = 0; i < localShadowCasters.size(); i++) {
		auto& caster = localShadowCasters[i];
		caster.score = -1.0f;
		caster.importance = caster.radius / std::max(caster.position.GetDistance(localShadowCameraPosition), caster.radius);
		if (caster.hidden || caster.radius <= 0.0f)
			continue;
		if (!IsLocalShadowCasterInView(caster, frame))
			continue;

		const bool everRendered = caster.slice >= 0 && caster.lastRenderedFrame != 0;
		const bool onScreen = IsLocalShadowCasterOnScreen(caster, frame);
		// Off-screen casters only pre-warm free slices; cached ones refresh once they are back on screen.
		if (!onScreen && (everRendered || !hasFreeSlice))
			continue;
		const float staleness = everRendered ? static_cast<float>(frame - caster.lastRenderedFrame) : 0.0f;
		const float importance = caster.importance;
		const float moveThreshold = std::max(LOCAL_SHADOW_MOVE_THRESHOLD, caster.radius * LOCAL_SHADOW_MOVE_RADIUS_FRACTION);
		float axisDelta = 0.0f;
		for (uint32_t row = 0; row < 3; row++)
			for (uint32_t column = 0; column < 3; column++)
				axisDelta = std::max(axisDelta, std::abs(caster.rotation.entry[row][column] - caster.renderedRotation.entry[row][column]));
		const bool moved = everRendered &&
		                   (caster.position.GetSquaredDistance(caster.renderedPosition) > moveThreshold * moveThreshold ||
							   caster.radius * axisDelta > moveThreshold);

		if (frame < caster.rejectUntilFrame && !(moved && caster.rejectStreak <= 1))
			continue;

		if (!everRendered) {
			caster.score = (onScreen ? LOCAL_SHADOW_NEWCOMER_SCORE : 0.0f) + importance;
			newcomers.push_back(i);
			continue;
		}
		if (moved) {
			caster.score = LOCAL_SHADOW_MOVED_SCORE + importance;
		} else if (caster.dynamic) {
			const float sticky = staleness <= 1.0f ? LOCAL_SHADOW_ACTOR_STICKY_BONUS : 0.0f;
			caster.score = LOCAL_SHADOW_ACTOR_SCORE + caster.actorImportance * (1.0f + LOCAL_SHADOW_ACTOR_STALENESS_WEIGHT * staleness + sticky);
		} else {
			const float urgency = LOCAL_SHADOW_AGE_URGENCY * staleness * (LOCAL_SHADOW_STATIC_IMPORTANCE_BASE + importance);
			caster.score = LOCAL_SHADOW_ACTOR_SCORE * urgency / (urgency + LOCAL_SHADOW_ACTOR_SCORE);
		}
		order.push_back(i);
	}

	if (limitAdmission && newcomers.size() > admissionBudget) {
		std::sort(newcomers.begin(), newcomers.end(), byScore);
		const bool staticOwner = std::any_of(localShadowSliceOwner.begin(), localShadowSliceOwner.end(), [&](RE::BSShadowLight* a_owner) {
			auto* ownerCaster = a_owner ? FindLocalShadowCaster(a_owner) : nullptr;
			return ownerCaster && !ownerCaster->dynamic;
		});
		auto preempt = std::find_if(newcomers.begin() + admissionBudget, newcomers.end(), [&](uint32_t a_index) {
			return localShadowCasters[a_index].dynamic && IsLocalShadowCasterOnScreen(localShadowCasters[a_index], frame);
		});
		const bool canPreempt = staticOwner && preempt != newcomers.end();
		if (canPreempt)
			std::swap(newcomers[admissionBudget], *preempt);
		newcomers.resize(admissionBudget + (canPreempt ? 1 : 0));
	}
	order.insert(order.end(), newcomers.begin(), newcomers.end());

	return !limitAdmission || admissionBudget > 0;
}

size_t LightLimitFix::PickLocalShadowCasters(eastl::vector<uint32_t>& a_order, size_t a_capacity)
{
	auto byScore = [&](uint32_t a_lhs, uint32_t a_rhs) {
		return localShadowCasters[a_lhs].score > localShadowCasters[a_rhs].score;
	};
	const uint32_t frame = localShadowFrame;
	auto& order = a_order;
	const size_t allowedCount = std::min<size_t>(order.size(), a_capacity);
	std::partial_sort(order.begin(), order.begin() + allowedCount, order.end(), byScore);

	if (allowedCount > 1 && order.size() > allowedCount) {
		bool staticAllowed = false;
		for (size_t i = 0; i < allowedCount && !staticAllowed; i++)
			staticAllowed = localShadowCasters[order[i]].score < LOCAL_SHADOW_ACTOR_SCORE;

		auto& lastAllowed = localShadowCasters[order[allowedCount - 1]];
		if (!staticAllowed && lastAllowed.score < LOCAL_SHADOW_MOVED_SCORE) {
			size_t best = order.size();
			uint32_t bestStaleness = LOCAL_SHADOW_STATIC_STARVE_FRAMES - 1;
			for (size_t i = allowedCount; i < order.size(); i++) {
				const auto& caster = localShadowCasters[order[i]];
				if (caster.score >= LOCAL_SHADOW_ACTOR_SCORE || caster.lastRenderedFrame == 0)
					continue;
				const uint32_t staleness = frame - caster.lastRenderedFrame;
				if (staleness > bestStaleness) {
					bestStaleness = staleness;
					best = i;
				}
			}
			if (best != order.size())
				std::swap(order[allowedCount - 1], order[best]);
		}
	}
	return allowedCount;
}

void LightLimitFix::NoteStarvedLocalShadowCasters(bool a_admissionOpen)
{
	const uint32_t frame = localShadowFrame;
	for (auto& caster : localShadowCasters) {
		// A light in range, on screen, with no cached map while the cache could take it.
		const bool starved = a_admissionOpen && caster.lastOnScreenFrame == frame && IsLocalShadowCasterInView(caster, frame) && !caster.hidden &&
		                     caster.radius > 0.0f && caster.lastRenderedFrame == 0;
		if (!starved) {
			caster.starvedSince = 0;
			continue;
		}
		if (caster.starvedSince == 0)
			caster.starvedSince = frame;
		if (frame - caster.starvedSince < LOCAL_SHADOW_STARVED_FRAMES || caster.starvedLogged)
			continue;
		caster.starvedLogged = true;
		logger::warn("[LLF] Local shadow light {} at ({:.0f}, {:.0f}, {:.0f}), radius {:.0f}, on screen for {} frames without a cached map",
			static_cast<const void*>(caster.light), caster.position.x, caster.position.y, caster.position.z, caster.radius, frame - caster.starvedSince);
	}
}

bool LightLimitFix::PickDCLFLocalShadowLights(std::span<const RE::BSShadowLight* const> a_candidates, std::span<const RE::BSShadowLight* const> a_required,
	std::span<const RE::BSShadowLight* const> a_refused, uint32_t a_room, std::vector<const RE::BSShadowLight*>& a_out)
{
	a_out.clear();
	localShadowAllowed.clear();
	if (!TrackLocalShadowCasters())
		return false;
	localShadowTrackedForPick = true;
	const uint32_t frame = localShadowFrame;

	// A light whose sphere is on screen counts as in range unless the game half refused it.
	for (auto* light : a_refused)
		if (auto* caster = FindLocalShadowCaster(const_cast<RE::BSShadowLight*>(light)))
			caster->refusedFrame = frame;
	for (auto& caster : localShadowCasters) {
		if (caster.lastOnScreenFrame != frame || caster.refusedFrame == frame)
			continue;
		caster.lastEligibleFrame = frame;
	}

	static eastl::vector<uint32_t> order;
	NoteStarvedLocalShadowCasters(ScoreLocalShadowCasters(order));

	// The required lights draw first. Of the rest, only the game half's candidates that the drawn camera sees can draw; the game
	// half chose them from the rotation's last order.
	const size_t required = std::min<size_t>(a_required.size(), a_room);
	for (size_t i = 0; i < required; i++) {
		localShadowAllowed.push_back(const_cast<RE::BSShadowLight*>(a_required[i]));
		a_out.push_back(a_required[i]);
	}
	order.erase(std::remove_if(order.begin(), order.end(), [&](uint32_t a_index) {
		const auto* light = localShadowCasters[a_index].light;
		return std::find(a_candidates.begin(), a_candidates.end(), light) == a_candidates.end() ||
		       std::find(a_required.begin(), a_required.end(), light) != a_required.end();
	}),
		order.end());
	localShadowDrawBudget = a_room;
	const size_t allowedCount = PickLocalShadowCasters(order, a_room - required);
	for (size_t i = 0; i < allowedCount; i++) {
		localShadowAllowed.push_back(localShadowCasters[order[i]].light);
		a_out.push_back(localShadowCasters[order[i]].light);
	}
	return true;
}

void LightLimitFix::PublishLocalShadowRotation()
{
	std::shared_ptr<std::vector<const RE::BSShadowLight*>> rotation;
	if (IsLocalShadowCacheActive()) {
		// The order the next pick would take, now that this frame's copies are counted: the game half keeps its candidates in it.
		// The candidates are picked as the render picks its lights, so a static light starved of renders is among them when only
		// actor-lit lights would lead, and the render's pick can swap it in.
		static eastl::vector<uint32_t> order;
		ScoreLocalShadowCasters(order);
		const size_t lead = PickLocalShadowCasters(order, LocalShadowCandidates::kMax - 1);
		std::stable_sort(order.begin() + lead, order.end(), [&](uint32_t a_lhs, uint32_t a_rhs) {
			return localShadowCasters[a_lhs].score > localShadowCasters[a_rhs].score;
		});
		rotation = std::make_shared<std::vector<const RE::BSShadowLight*>>();
		rotation->reserve(order.size());
		for (auto index : order)
			rotation->push_back(localShadowCasters[index].light);
	}
	localShadowRotation.Publish(std::move(rotation));
}

std::shared_ptr<const std::vector<const RE::BSShadowLight*>> LightLimitFix::LocalShadowRotation() const
{
	return localShadowRotation.Load();
}

void LightLimitFix::FollowLocalShadowGraph()
{
	const auto shape = LocalShadowsPasses::Get().Adopted();
	if (shape.slots == localShadowCacheSlots && shape.resolution == localShadowCacheResolution && shape.engineResolution == localShadowEngineResolution &&
		shape.engineSlices == localShadowEngineSlices)
		return;
	localShadowCacheSlots = shape.slots;
	localShadowCacheResolution = shape.resolution;
	localShadowEngineResolution = shape.engineResolution;
	localShadowEngineSlices = shape.engineSlices;
	localShadowCacheFormat = shape.format;
	localShadowSliceOwner.assign(shape.slots, nullptr);
	for (auto& caster : localShadowCasters) {
		caster.slice = -1;
		caster.lastRenderedFrame = 0;
	}
	if (shape.slots)
		logger::info("[LLF] Local shadow cache: {} slots at {}x{} ({}), engine shadow maps {}x{} ({} slices), render graph copy, from the adopted frame revision",
			shape.slots, shape.resolution, shape.resolution, shape.format == DXGI_FORMAT_R16_UNORM ? "R16_UNORM" : "R32_FLOAT", shape.engineResolution, shape.engineResolution, shape.engineSlices);
	else
		logger::info("[LLF] Local shadow cache: off in the adopted frame revision");
}

bool LightLimitFix::IsLocalShadowCasterInView(const LocalShadowCaster& a_caster, uint32_t a_frame)
{
	return a_caster.lastEligibleFrame != 0 && a_frame - a_caster.lastEligibleFrame <= LOCAL_SHADOW_CAMERA_HOLD_FRAMES;
}

bool LightLimitFix::IsLocalShadowSliceReclaimable(const LocalShadowCaster* a_owner, uint32_t a_frame)
{
	if (!a_owner || a_owner->lastRenderedFrame == 0 || !IsLocalShadowCasterOnScreen(*a_owner, a_frame))
		return true;
	if (a_frame - a_owner->lastRenderedFrame < LOCAL_SHADOW_EVICT_AGE)
		return false;
	return !IsLocalShadowCasterInView(*a_owner, a_frame) || a_owner->hidden || a_owner->radius <= 0.0f || a_frame < a_owner->rejectUntilFrame;
}

int32_t LightLimitFix::AcquireLocalShadowSlice(RE::BSShadowLight* a_light, uint32_t a_frame)
{
	int32_t evictSlice = -1;
	uint32_t evictFrame = UINT32_MAX;
	for (size_t slice = 0; slice < localShadowSliceOwner.size(); slice++) {
		auto owner = localShadowSliceOwner[slice];
		auto* ownerCaster = owner ? FindLocalShadowCaster(owner) : nullptr;
		if (!ownerCaster) {
			localShadowSliceOwner[slice] = a_light;
			return static_cast<int32_t>(slice);
		}
		if (!IsLocalShadowSliceReclaimable(ownerCaster, a_frame))
			continue;
		if (ownerCaster->lastRenderedFrame < evictFrame) {
			evictFrame = ownerCaster->lastRenderedFrame;
			evictSlice = static_cast<int32_t>(slice);
		}
	}

	auto* acquirer = FindLocalShadowCaster(a_light);
	if (acquirer && !IsLocalShadowCasterOnScreen(*acquirer, a_frame))
		return -1;
	if (evictSlice < 0 && acquirer && acquirer->dynamic) {
		bool victimInView = true;
		float victimImportance = FLT_MAX;
		for (size_t slice = 0; slice < localShadowSliceOwner.size(); slice++) {
			auto* ownerCaster = FindLocalShadowCaster(localShadowSliceOwner[slice]);
			if (!ownerCaster || ownerCaster->dynamic || ownerCaster->lastRenderedFrame == a_frame)
				continue;
			const bool inView = IsLocalShadowCasterInView(*ownerCaster, a_frame);
			if (evictSlice < 0 || (victimInView && !inView) || (inView == victimInView && ownerCaster->importance < victimImportance)) {
				evictSlice = static_cast<int32_t>(slice);
				victimInView = inView;
				victimImportance = ownerCaster->importance;
			}
		}
	}

	if (evictSlice < 0)
		return -1;

	if (auto* evicted = FindLocalShadowCaster(localShadowSliceOwner[evictSlice])) {
		evicted->slice = -1;
		evicted->lastRenderedFrame = 0;
	}
	localShadowSliceOwner[evictSlice] = a_light;
	return evictSlice;
}

void LightLimitFix::CopyLocalShadowMaps()
{
	localShadowStatRendered = 0;
	localShadowStatCached = 0;

	const auto* lightSet = DCLF::Features::Shadows::Native::RenderSet();
	if (!lightSet)
		return;

	FollowLocalShadowGraph();
	if (!localShadowCacheSlots)
		return;
	// At most one per engine slice: a slice two casters claim is not copied.
	std::array<LocalShadowsPasses::Copy, LocalShadowsPasses::kMaxCopies> copies{};
	size_t copyCount = 0;

	const uint32_t frame = localShadowFrame;
	const uint32_t scale = std::max(localShadowEngineResolution / localShadowCacheResolution, 1u);
	assert(std::has_single_bit(scale));

	static Util::OnceFlag loggedMapping;

	const uint32_t engineSliceCount = std::min(ENGINE_SHADOW_MAP_SLICES, localShadowEngineSlices);

	// A capture's local-shadows.csv: every light looked at below, with what became of its copy.
	namespace History = DCLF::Features::Portals::History;
	const bool recording = History::Active();
	static std::vector<History::LocalShadowRow> notes;
	notes.clear();
	const float biasTexelScale = static_cast<float>(scale);
	const auto note = [&](const RE::BSShadowLight* a_light, const LocalShadowCaster* a_caster, const LocalShadowRenderInfo* a_info, const char* a_outcome,
						  uint32_t a_claims) {
		if (!recording)
			return;
		auto& row = notes.emplace_back();
		row.light = a_light;
		row.outcome = a_outcome;
		row.claims = a_claims;
		if (a_info) {
			row.type = !a_info->parabolic ? "spot" : a_info->maps == 2 ? "omni" :
			                                                             "hemisphere";
			row.target = a_info->renderTarget;
			row.engineSlice = a_info->engineSlice;
			row.mapRadius = a_info->radius;
			row.depthBias = a_info->biasScale * LOCAL_SHADOW_DEPTH_BIAS * biasTexelScale;
		}
		if (a_caster) {
			row.cacheSlice = a_caster->slice;
			// The values the cache's data holds for the light, from its last copy: what a lookup reads.
			row.lookupRadius = a_caster->lastRenderedFrame != 0 ? a_caster->shadowParams.y : 0.0f;
			row.trackedRadius = a_caster->radius;
			if (a_caster->lastRenderedFrame != 0)
				row.depthBias = a_caster->shadowParams.z;
		}
	};

	struct PendingLocalShadowCopy
	{
		RE::BSShadowLight* light;
		LocalShadowCaster* caster;
		LocalShadowRenderInfo info;
	};
	static eastl::vector<PendingLocalShadowCopy> pending;
	pending.clear();
	uint32_t sliceClaims[ENGINE_SHADOW_MAP_SLICES] = {};

	for (const auto& entry : localShadowDrawnViews) {
		auto* light = entry.light;
		auto* caster = FindLocalShadowCaster(light);
		if (!caster) {
			note(light, nullptr, nullptr, "not a tracked caster", 0);
			continue;
		}
		if (caster->lastRenderedFrame == frame) {
			note(light, caster, nullptr, "copied already this frame", 0);
			continue;
		}

		// The projection and bias are the light's own. The target and slice are the ones its view was drawn into.
		LocalShadowRenderInfo info{};
		const auto* captured = lightSet->Find(light);
		if (!captured || !ReadLocalShadowRenderInfo(*captured, info)) {
			note(light, caster, nullptr, captured ? "no maps in the light set" : "not in the light set", 0);
			continue;
		}
		info.renderTarget = static_cast<int32_t>(entry.target);
		info.engineSlice = entry.slice;

		if (info.renderTarget != static_cast<int32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS)) {
			note(light, caster, &info, "not drawn into kSHADOWMAPS", 0);
			continue;
		}

		if (info.engineSlice >= engineSliceCount) {
			static Util::FrameThrottle missingSliceLog{ LOCAL_SHADOW_LOG_INTERVAL_FRAMES };
			if (missingSliceLog.Ready(frame))
				logger::debug("[LLF] Shadow caster without a usable engine slice (shadowmapIndex {}, maskIndex {}, renderTarget {})", info.engineSlice, info.maskIndex, info.renderTarget);
			note(light, caster, &info, "no usable engine slice", 0);
			continue;
		}
		if (loggedMapping.First())
			logger::info("[LLF] Local shadow slice mapping: shadowmapIndex {}, maskIndex {}, renderTarget {}, parabolic {}, shadowMapCount {}", info.engineSlice, info.maskIndex, info.renderTarget, info.parabolic, info.maps);

		sliceClaims[info.engineSlice]++;
		pending.push_back({ light, caster, info });
	}

	for (auto& entry : pending) {
		auto* light = entry.light;
		auto* caster = entry.caster;
		const auto& info = entry.info;
		const uint32_t engineSlice = info.engineSlice;

		if (sliceClaims[engineSlice] > 1) {
			static Util::FrameThrottle collisionLog{ LOCAL_SHADOW_LOG_INTERVAL_FRAMES };
			if (collisionLog.Ready(frame))
				logger::debug("[LLF] Engine shadow slice {} claimed by {} casters this frame; skipping the copy", engineSlice, sliceClaims[engineSlice]);
			note(light, caster, &info, "engine slice shared", sliceClaims[engineSlice]);
			continue;
		}

		if (caster->slice < 0) {
			caster->slice = AcquireLocalShadowSlice(light, frame);
			if (caster->slice < 0) {
				caster->slotDeniedFrame = frame;
				note(light, caster, &info, "no cache slot", sliceClaims[engineSlice]);
				continue;
			}
		}
		copies[copyCount++] = { engineSlice, static_cast<uint32_t>(caster->slice) };

		DirectX::XMMATRIX projection = DirectX::XMLoadFloat4x4(&info.lightTransform);
		DirectX::XMStoreFloat4x4(&caster->shadowProj, projection);

		const auto [type, spotFalloff] = ShadowTypeOf(info);
		caster->shadowParams = float4{ static_cast<float>(type), info.radius, info.biasScale * LOCAL_SHADOW_DEPTH_BIAS * biasTexelScale, 1.0f };
		caster->shadowParams2 = float4{ spotFalloff, 0.0f, 0.0f, 0.0f };
		if (caster->lastRenderedFrame != 0)
			caster->intervalEma += LOCAL_SHADOW_INTERVAL_EMA_WEIGHT * (std::min(static_cast<float>(localShadowStep - caster->lastRenderedStep), LOCAL_SHADOW_INTERVAL_EMA_MAX) - caster->intervalEma);
		else
			caster->shadowReadyFrame = frame;
		caster->lastRenderedFrame = frame;
		caster->lastRenderedStep = localShadowStep;
		caster->renderedPosition = caster->position;
		caster->renderedRotation = caster->rotation;
		caster->rejectStreak = 0;
		localShadowStatRendered++;
		note(light, caster, &info, "copied", sliceClaims[engineSlice]);
	}

	if (recording) {
		const auto& prepared = RenderGraph::Engine::Native::Scene::Current();
		const std::uint64_t inputs = prepared.valid && prepared.pointLights && prepared.pointLights->casterInputs ? prepared.pointLights->id : 0;
		const std::uint64_t renderFrame = globals::state ? globals::state->frameCountAtomic.load(std::memory_order_relaxed) : 0;
		History::NoteLocalShadows(renderFrame, frame, inputs, notes);
	}

	if (localShadowStatRendered < localShadowDrawBudget) {
		for (auto* allowed : localShadowAllowed) {
			auto* caster = FindLocalShadowCaster(allowed);
			// A view that is only late, after a graph rebuild for one, says nothing about its light.
			if (!caster || caster->viewDecidedFrame != frame || caster->lastRenderedFrame == frame || caster->slotDeniedFrame == frame)
				continue;
			caster->rejectStreak = std::min(caster->rejectStreak + 1, LOCAL_SHADOW_REJECT_MAX_STREAK);
			caster->rejectUntilFrame = frame + std::min(LOCAL_SHADOW_REJECT_BASE_FRAMES << caster->rejectStreak, LOCAL_SHADOW_REJECT_MAX_FRAMES);
		}
	}

	const auto& eye = Snapshot::FrameCamera::Main().GetCameraPosAdjust();
	// Unwritten slots are zero; no light flagged LocalShadow points at them.
	localShadowFrameData.assign(localShadowCacheSlots, LocalShadowData{});
	for (auto& caster : localShadowCasters) {
		if (caster.slice < 0 || caster.lastRenderedFrame == 0 || static_cast<uint32_t>(caster.slice) >= localShadowCacheSlots)
			continue;
		LocalShadowData data{};
		data.ShadowProj = RelativeTo(eye, caster.shadowProj);
		data.Params = caster.shadowParams;
		if (static_cast<uint32_t>(caster.shadowParams.x) != LOCAL_SHADOW_TYPE_SPOT)
			data.Params.w = GetLocalShadowFadeIn(caster, frame);
		data.Params2 = caster.shadowParams2;
		if (caster.dynamic) {
			const float expectedInterval = std::max(caster.intervalEma, static_cast<float>(localShadowStep - caster.lastRenderedStep) + 1.0f);
			data.Params2.y = std::min((expectedInterval - 1.0f) * (caster.actorSpeed + LOCAL_SHADOW_ANIMATION_SPEED * localShadowStepSeconds), LOCAL_SHADOW_MAX_SLACK);
		}
		data.Origin = float4{ eye.x, eye.y, eye.z, 0.0f };
		localShadowFrameData[caster.slice] = data;
		localShadowStatCached++;
	}

	LocalShadowsPasses::Get().SetFrame({ copies.data(), copyCount }, std::as_bytes(std::span(localShadowFrameData.data(), localShadowFrameData.size())));
}

std::array<LightLimitFix::LocalShadowData, LightLimitFix::SHADOW_MASK_CHANNEL_COUNT> LightLimitFix::DrawnShadowLights()
{
	std::array<LocalShadowData, SHADOW_MASK_CHANNEL_COUNT> shadows{};
	const auto* lightSet = DCLF::Features::Shadows::Native::RenderSet();
	if (!lightSet)
		return shadows;
	const auto engine = RenderGraph::Frame::Revision::Adopted().Get(RenderGraph::Frame::Vars::EngineShadowMap());
	const float texel = 1.0f / static_cast<float>(std::max(engine.size.width, 1u));
	const auto& eye = Snapshot::FrameCamera::Main().GetCameraPosAdjust();
	// Only drawn views: another light's slice holds no depth of its own. The render's pick gave each light a channel and a slice of its own.
	static std::vector<DCLF::Integrations::LightLimitFix::LocalShadowView> views;
	static std::vector<const RE::BSShadowLight*> dropped;
	DCLF::Integrations::LightLimitFix::DrawnLocalShadowViews(views, dropped);
	for (const auto& view : views) {
		LocalShadowRenderInfo info{};
		const auto* light = lightSet->Find(view.light);
		if (!light || !ReadLocalShadowRenderInfo(*light, info) || info.maskIndex >= shadows.size())
			continue;
		const auto [type, spotFalloff] = ShadowTypeOf(info);
		auto& data = shadows[info.maskIndex];
		data.ShadowProj = RelativeTo(eye, info.lightTransform);
		data.Params = float4{ static_cast<float>(type), info.radius, info.biasScale * LOCAL_SHADOW_DEPTH_BIAS, 1.0f };
		data.Params2 = float4{ spotFalloff, 0.0f, static_cast<float>(view.slice), texel };
		data.Origin = float4{ eye.x, eye.y, eye.z, 0.0f };
	}
	return shadows;
}

bool LightLimitFix::LocalShadowsOnGraph() const
{
	return localShadowsAtStartup && LocalShadowsPasses::Get().Adopted();
}

void LightLimitFix::EarlyPrepass()
{
	// The cache follows the adopted revision, which turns it off by itself.
	if (!localShadowsAtStartup)
		return;

	ZoneScoped;
	FollowDCLFShadowViews();
	CopyLocalShadowMaps();
	PublishLocalShadowRotation();
}

void LightLimitFix::FollowDCLFShadowViews()
{
	localShadowDrawnViews.clear();
	// The render pick started the cache's frame (PickDCLFLocalShadowLights) unless this render picked no lights.
	const bool picked = std::exchange(localShadowTrackedForPick, false);
	if (!picked)
		localShadowAllowed.clear();
	if (!picked && !TrackLocalShadowCasters())
		return;
	if (!IsLocalShadowCacheActive())
		return;
	namespace Integration = DCLF::Integrations::LightLimitFix;
	static std::vector<Integration::LocalShadowView> views;
	static std::vector<const RE::BSShadowLight*> dropped;
	Integration::DrawnLocalShadowViews(views, dropped);
	const uint32_t frame = localShadowFrame;
	for (const auto* light : dropped) {
		if (auto* caster = FindLocalShadowCaster(const_cast<RE::BSShadowLight*>(light)))
			caster->viewDecidedFrame = frame;
	}
	for (const auto& view : views) {
		auto* light = const_cast<RE::BSShadowLight*>(view.light);
		auto* caster = FindLocalShadowCaster(light);
		// A light the scene node no longer lists has no caster to cache.
		if (!caster)
			continue;
		caster->lastEligibleFrame = frame;
		caster->viewDecidedFrame = frame;
		localShadowDrawnViews.push_back({ light, view.target, view.slice });
	}
	if (picked)
		return;
	// A light whose sphere is on screen counts as in range.
	for (auto& caster : localShadowCasters) {
		if (caster.lastOnScreenFrame != frame)
			continue;
		caster.lastEligibleFrame = frame;
	}
}
