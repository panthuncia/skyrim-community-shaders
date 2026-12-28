// Grass's GPU tables and programs, and the depth commit hook that uploads the mirror's changes and the per-frame draw row into them.
// The draw row also carries the engine's per-frame grass values (wind, sun, fade, the camera), which DCLF's frame start takes on the
// game side into the frame's globals; the commit reads them from there.

// Helpers.h first. volk must precede every Vulkan header in the translation unit.
#include "Features/DrawcallLimitFix/Features/Grass/GrassTables.h"
#include "EnginePorts/Textures/GpuTextures.h"
#include "EnginePorts/Textures/TextureFeedback.h"
#include "Features/DrawcallLimitFix/Features/Grass/Diagnostics/GrassEvents.h"
#include "Features/DrawcallLimitFix/Features/Grass/GrassMirror.h"
#include "Features/GrassCollision.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/Extensions/Commits.h"
#include "SceneRenderer/Extensions/FrameBindings.h"
#include "SceneRenderer/Extensions/PassContext.h"
#include "SceneRenderer/Extensions/SceneResources.h"
#include "SceneRenderer/Gpu/NamedRefs.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelinesRhi.h"
#include "SceneRenderer/Gpu/PooledBackings.h"
#include "SceneRenderer/Observe/Hooks.h"
#include "SceneRenderer/Observe/LeaseEvents.h"
#include "SceneRenderer/Observe/Observation.h"
#include "SceneRenderer/Render/Dropped.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Render/Payload/Uploads.h"
#include "SceneRenderer/Render/Payload/Versioned.h"
#include "SceneRenderer/Render/Readback/Readbacks.h"
#include "SceneRenderer/Render/Resources/Helpers.h"
#include "SceneRenderer/Render/Resources/SceneBufferSet.h"
#include "SceneRenderer/Render/Resources/SceneBuffers.h"
#include "SceneRenderer/Render/Resources/TableSizes.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "SceneRenderer/Shading/LightingConstants.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/PresentationClock.h"
#include "TextureStreaming/Streamer.h"
#include "Utils/Zones.h"

#include "GrassShared/GrassFrame.h"

#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/ShaderBindings.h"
#include <Resources/Buffers/Buffer.h>
#include <rhi.h>

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Gpu/SetupPrograms.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

#include <cstring>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace DCLF::Features::Grass
{
	namespace
	{
		using namespace GrassInstances;

		Api::SceneResourcesId tablesId;

		static_assert(TextureFeedback::kGrassSlots == kMaxDrawSlots);

		// An instance slot's bytes in the four tables that have a row per slot.
		constexpr std::uint64_t kInstanceSlotBytes = sizeof(Instance) + sizeof(std::uint32_t) + sizeof(InstanceFrame) + kVisibleUnitBytes;
		constexpr std::uint32_t kInitialInstances = 256 * 1024, kInitialShapes = 4096, kInitialMeshes = 256;

		// The engine's per-frame grass values in the frame's globals (game side, DCLF's frame start). The values are reverse-engineered
		// from BSGrassShader::SetupGeometry and SetupTechnique.
		enum GameValue : std::uint32_t
		{
			kWindTimer,     // the timer at 0x142033090
			kWindStrength,  // the grass wind clamped to 60, times fWindGrassMultiplier:Display
			kShadowClamp,   // the sun's direction .w
			kFogNearW,      // the sun's colour .w
			kSun,           // 1 with ShadowSceneNode 0's sun light, then its direction (negated), diffuse and ambient
			kSunDirection,
			kSunDiffuse = kSunDirection + 3,
			kSunAmbient = kSunDiffuse + 3,
			kCamera = kSunAmbient + 3,  // 1 with the world camera, then its position and its frustum's top
			kCameraPosition,
			kCameraTop = kCameraPosition + 3,
			kAlphaParams,                   // two floats
			kFadeClock = kAlphaParams + 2,  // the engine's frame times (BSShaderManager::State timerValues[1]) summed over the captures
			kGameValues,
		};
		Api::FrameGlobalsSlot gameSlot;  // install

		void CaptureGameValues(float* a_out)
		{
			a_out[kWindTimer] = Engine::Global<float>(Address::kWindTimer);
			a_out[kWindStrength] = std::min(Engine::Global<float>(Address::kWindSpeed), 60.0f) * Engine::Global<float>(Address::kWindGrassMultiplier);
			a_out[kShadowClamp] = Engine::Global<float>(Address::kShadowClampValue);
			a_out[kFogNearW] = Engine::Global<float>(Address::kFogNearColorW);
			auto* state = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState);
			auto* scene = state ? state->shadowSceneNode[0] : nullptr;
			auto* sun = scene ? scene->GetRuntimeData().sunLight : nullptr;
			if (auto* light = sun ? static_cast<RE::NiDirectionalLight*>(sun->light.get()) : nullptr) {
				const auto& direction = light->GetWorldDirection();
				const auto& data = light->GetLightRuntimeData();
				a_out[kSun] = 1.0f;
				const float values[9]{ -direction.x, -direction.y, -direction.z, data.diffuse.red, data.diffuse.green, data.diffuse.blue, data.ambient.red,
					data.ambient.green, data.ambient.blue };
				std::memcpy(a_out + kSunDirection, values, sizeof(values));
			}
			if (auto* camera = CS_ENGINE_READ(Camera, CapturePoint, RE::Main::WorldRootCamera())) {
				a_out[kCamera] = 1.0f;
				const auto& translate = camera->world.translate;
				a_out[kCameraPosition] = translate.x;
				a_out[kCameraPosition + 1] = translate.y;
				a_out[kCameraPosition + 2] = translate.z;
				a_out[kCameraTop] = std::abs(camera->GetRuntimeData2().viewFrustum.fTop);
			}
			a_out[kAlphaParams] = Engine::Global<float>(Address::kAlphaParams);
			a_out[kAlphaParams + 1] = Engine::Global<float>(Address::kAlphaParams + 4);
			// Once per capture (each game update's frame start), so a repeated render or a ticket that is never rendered changes nothing.
			// A double: after a day and a half a frame's time is below a float's step and the clock would stand still.
			static double fadeClock = 0.0;
			if (state)
				fadeClock += state->timerValues[1];
			a_out[kFadeClock] = static_cast<float>(fadeClock);
		}

		/** @brief A game value as the frame's ticket took it. */
		float Taken(std::uint32_t a_value)
		{
			return gameSlot ? FrameGlobals::Current().features[gameSlot.first + a_value] : 0.0f;
		}

		// The shader multiplies this by the shape's wave period. The timer scaled to 1/600 of a turn as the engine does, at the render's
		// game time (PresentationClock::AtGameTime): it moves every render between the tickets' timers. Render owner.
		float WindTimeBase()
		{
			static Snapshot::Presented<double, Snapshot::ClockTraits> timer;
			const double ticket = Taken(kWindTimer);
			const double presented = Snapshot::PresentationClock::AtGameTime(timer, FrameGlobals::Current().gameTime, ticket);
			return static_cast<float>(presented) * (1.0f / 600.0f) * 6.28318f;
		}

		// The direction lives in each bucket row.
		void SampleWind(float (&a_wind)[4])
		{
			a_wind[0] = 0.0f;
			a_wind[1] = 0.0f;
			a_wind[2] = Taken(kWindStrength);
			a_wind[3] = 0.0f;
		}

		void WriteWind(const GrassTables& a_tables, DrawRow& a_row)
		{
			a_row.wind.engineStrength = a_row.windVector[2];
			if (!a_tables.windy)
				return;
			const auto& wind = a_tables.wind;
			a_row.wind.constants = wind.constants;
			std::copy_n(wind.stormTime, 2, a_row.wind.stormTime);
			a_row.wind.enabled = 1;
			a_row.windVector[2] *= wind.swayScale;
			if (wind.followShared) {
				std::copy_n(wind.direction, 2, a_row.windVector);
				a_row.windVector[3] = 1.0f;
			}
		}

		// The sun as SetupGeometry reads it, from ShadowSceneNode 0's sun light.
		void SampleLight(DrawRow& a_row)
		{
			a_row.dirLightDirection[3] = Taken(kShadowClamp);
			a_row.dirLightColor[3] = Taken(kFogNearW);
			if (Taken(kSun) == 0.0f)
				return;
			for (std::uint32_t c = 0; c < 3; ++c) {
				a_row.dirLightDirection[c] = Taken(kSunDirection + c);
				a_row.dirLightColor[c] = Taken(kSunDiffuse + c);
				a_row.ambientColor[c] = Taken(kSunAmbient + c);
			}
		}

		float IniFloat(const char* a_name, float a_fallback)
		{
			auto* setting = RE::GetINISetting(a_name);
			return setting ? setting->GetFloat() : a_fallback;
		}

		// The cull values follow Grass Optimizations' CullParams. Returns false without a camera.
		bool SampleCull(DrawRow& a_row)
		{
			auto* renderer = CS_ENGINE_READ(Renderer, CapturePoint, globals::game::renderer);
			if (Taken(kCamera) == 0.0f || !renderer)
				return false;
			const auto settings = GrassShared::Settings();
			static const float startFade = IniFloat("fGrassStartFadeDistance:Grass", 6000.0f);
			static const float vanillaMax = startFade + IniFloat("fGrassFadeRange:Grass", 2000.0f);
			const float maxDistance = settings.RenderDistanceOverride > 0.0f ? settings.RenderDistanceOverride : vanillaMax;
			auto& cull = a_row.cull;
			cull.edgeFadeFraction = settings.EnableEdgeFade ? std::clamp(settings.EdgeFadeFraction, 0.0f, 1.0f) : 0.0f;
			cull.fullDetailPx = settings.FullDetailPixelSize;
			cull.minKeep = std::clamp(settings.MinDensity, 0.0f, 1.0f);
			cull.fadeBand = 0.15f;
			cull.costBias = settings.MeshCostBias;
			cull.costBiasStart = std::max(0.0f, settings.CostBiasStartDistance);
			const auto [screenWidth, screenHeight] = renderer->GetScreenSize();
			const float top = Taken(kCameraTop);
			cull.projScale = top > 0.0f ? static_cast<float>(screenHeight) / (2.0f * top) : 0.0f;
			cull.maxDistSq = maxDistance * maxDistance;
			cull.alphaParam1 = Taken(kAlphaParams);
			// Grass Optimizations ends the engine's fade at its own render distance.
			cull.alphaParam2 = settings.valid ? maxDistance : Taken(kAlphaParams + 1);
			cull.invisibleFadeCull = settings.InvisibleFadeCull;
			cull.simpleShadingPx = std::max(0.0f, settings.SimpleShadingPixelSize);
			const float collision = std::max(0.0f, settings.CollisionDistance);
			cull.collisionDistSq = collision * collision;
			cull.midLodPx = settings.MidLODPixelSize;
			cull.farLodPx = settings.EnableMidLOD ? std::min(settings.FarLODPixelSize, settings.MidLODPixelSize) : settings.FarLODPixelSize;
			cull.lodBandPx = std::max(0.0f, settings.MeshLODBandPixels);
			cull.occlusionDepthBias = std::max(0.0f, settings.OcclusionDepthBias);
			cull.occlusionTightness = std::clamp(settings.OcclusionTightness, 0.0f, 1.0f);
			cull.flags = (settings.EnableMeshLOD && settings.EnableMidLOD ? kCullMidLod : 0u) | (settings.EnableMeshLOD && settings.EnableFarLOD ? kCullFarLod : 0u) |
			             (settings.EnableOcclusionCulling ? kCullOcclusion : 0u);
			return true;
		}

		ID3D11ShaderResourceView* ViewOf(const RE::NiSourceTexture* a_texture)
		{
			return a_texture && a_texture->rendererTexture ? reinterpret_cast<ID3D11ShaderResourceView*>(a_texture->rendererTexture->resourceView) : nullptr;
		}

		enum class Placeholder
		{
			White,
			Black,
			FlatNormal
		};

		// Stands in for a PBR tier's missing maps, and for the shadow mask without bShadowsOnGrass.
		ID3D11ShaderResourceView* DefaultView(Placeholder a_kind)
		{
			auto* state = CS_ENGINE_READ(GraphicsState, RecordTime, globals::game::graphicsState);
			if (!state)
				return nullptr;
			auto& data = state->GetRuntimeData();
			switch (a_kind) {
			case Placeholder::Black:
				return ViewOf(data.defaultTextureBlack.get());
			case Placeholder::FlatNormal:
				return ViewOf(data.defaultTextureNormalMap.get());
			default:
				return ViewOf(data.defaultTextureWhite.get());
			}
		}

		template <class Row>
		bool Bind(OwnedRow<Row>& a_row, DescriptorIndex Row::* a_field, ID3D11ShaderResourceView* a_view)
		{
			GpuTextures::Binding binding;
			return GpuTextures::Get().ResolveBinding(a_view, 0).Take(binding).Ready() && a_row.Bind(a_field, std::move(binding));
		}

		constexpr Util::Outcome kBound{ .answer = Util::Answer::Ready };

		// A tier's texture. It follows a streamed texture's window (FollowRelocatedTextures), and waits for the first one to be loaded
		// in the background rather than load it here.
		Util::Outcome BindFollowing(OwnedRow<TextureRow>& a_row, DescriptorIndex TextureRow::* a_field, ID3D11ShaderResourceView* a_view)
		{
			if (!a_view)
				return { .why = "one of its textures was not loaded" };
			GpuTextures::Binding binding;
			const Util::Outcome outcome = GpuTextures::Get().ResolveFollowingWindow(a_view, 0).Take(binding);
			if (outcome.Ready() && !a_row.Bind(a_field, std::move(binding)))
				return { .why = "one of its textures has no descriptor" };
			return outcome;
		}

		template <class Row>
		bool BindSampler(OwnedRow<Row>& a_row, DescriptorIndex Row::* a_field, std::uint32_t a_address, std::uint32_t a_filter)
		{
			return a_row.Bind(a_field, GpuTextures::Get().SamplerBinding(a_address, a_filter));
		}

		constexpr std::size_t kTierTextures = 7;
		constexpr std::array<DescriptorIndex TextureRow::*, kTierTextures> kTextureFields{ &TextureRow::diffuseIndex, &TextureRow::normalIndex, &TextureRow::rmaosIndex,
			&TextureRow::featuresIndex, &TextureRow::fuzzIndex, &TextureRow::emissiveIndex, &TextureRow::displacementIndex };

		using TierViews = std::array<ID3D11ShaderResourceView*, kTierTextures>;

		// A tier's own views, in kTextureFields' order. Null for a texture it has none of.
		TierViews OwnViews(const TierTextures& a_textures)
		{
			return { ViewOf(a_textures.diffuse), ViewOf(a_textures.normal), ViewOf(a_textures.rmaos), ViewOf(a_textures.features0), ViewOf(a_textures.features1),
				ViewOf(a_textures.emissive), ViewOf(a_textures.displacement) };
		}

		// What the tier's row names. Without True PBR that is the diffuse only.
		TierViews BoundViews(const TierTextures& a_textures, bool a_pbr)
		{
			if (!a_pbr)
				return { ViewOf(a_textures.diffuse) };
			// Emissive is read whenever the full mesh has it, also in a tier without maps.
			constexpr std::array<Placeholder, kTierTextures> kPlaceholders{ Placeholder::White, Placeholder::FlatNormal, Placeholder::White, Placeholder::White, Placeholder::White,
				Placeholder::Black, Placeholder::White };
			TierViews views = OwnViews(a_textures);
			for (std::size_t i = 1; i < views.size(); ++i)
				if (!views[i])
					views[i] = DefaultView(kPlaceholders[i]);
			return views;
		}

		// Rebinds when a texture's window changed. While a texture is not there, the outcome says why and
		// the row keeps its last bindings, which own the windows they name.
		Util::Outcome BindTier(Bucket::Tier& a_tier, bool a_pbr)
		{
			if (a_tier.bound)
				return kBound;
			DCLF_ZONE("CS.DCLF.Grass.BindTier");
			OwnedRow<TextureRow> row;
			const auto views = BoundViews(a_tier.textures, a_pbr);
			if (a_pbr) {
				row.Plain().layoutTexel = kPlainLayoutTexel;
			} else if (views[0]) {
				std::array<float, 4> texel{};
				const auto state = TextureStreaming::FileTexel(views[0], texel);
				if (state == TextureStreaming::TexelState::Pending)
					return { Util::Answer::Pending, Util::Wake::WindowInstalled, "its diffuse texture's file is being read" };
				row.Plain().layoutTexel = state == TextureStreaming::TexelState::Ready ? PackLayoutTexel(texel) : 0u;
			}
			for (std::size_t i = 0; i < (a_pbr ? kTierTextures : 1); ++i)
				if (const Util::Outcome bound = BindFollowing(row, kTextureFields[i], views[i]); !bound.Ready())
					return bound;
			a_tier.row = std::move(row);
			a_tier.drawable = true;
			a_tier.bound = true;
			return kBound;
		}

		Util::Outcome BindSamplers(Bucket& a_bucket)
		{
			if (a_bucket.samplersBound)
				return kBound;
			OwnedRow<BucketRow> row(a_bucket.row.Plain());
			// Always clamp the diffuse, as BSGrassShader::SetupTechnique does. With wrap, the opposite edge's stems bleed into the
			// card's corners and pass the alpha test.
			constexpr std::uint32_t kDiffuseAddress = 0;
			if (!BindSampler(row, &BucketRow::depthSampler, kDiffuseAddress, 2) || !BindSampler(row, &BucketRow::colourSampler, kDiffuseAddress, 3) ||
				(a_bucket.key.pbr && !BindSampler(row, &BucketRow::pbrSampler, std::min(a_bucket.key.clampMode, 3u), 3)))
				return { .why = "it has no sampler" };
			a_bucket.row = std::move(row);
			a_bucket.samplersBound = true;
			return kBound;
		}

		// Binds the tiers that have a mesh. False when one of them has to be tried again.
		bool BindBucket(Bucket& a_bucket)
		{
			const Util::Outcome samplers = BindSamplers(a_bucket);
			// Without its map the scale is 0 and nothing is displaced.
			a_bucket.row.Plain().pbrParams1[3] = ViewOf(a_bucket.tiers[0].textures.displacement) ? a_bucket.source.displacementScale : 0.0f;
			bool bound = true;
			for (std::uint32_t t = 0; t < kTiers; ++t) {
				auto& tier = a_bucket.tiers[t];
				if (!a_bucket.meshes[t])
					continue;
				const Util::Outcome outcome = samplers.Ready() ? BindTier(tier, a_bucket.key.pbr) : samplers;
				if (outcome.Ready())
					continue;
				bound = false;
				// Its last bindings still draw it if it has any.
				if (!outcome.Waits() && !tier.drawable && !std::exchange(tier.reported, true)) {
					const auto* diffuse = tier.textures.diffuse;
					NoteDropped("grass", outcome.why, diffuse && diffuse->name.c_str() ? diffuse->name.c_str() : "a texture without a name");
				}
			}
			return bound;
		}

		// A tier is drawn once it has all its textures. Until then a more detailed one stands in for a LOD tier, and the
		// bucket draws nothing without the full mesh's.
		void SendBucket(const Bucket& a_bucket, const GrassTables& a_tables, Draws::LatchedUploads& a_uploads, std::uint64_t a_offset)
		{
			OwnedRow<BucketRow> row = a_bucket.row;
			auto& plain = row.Plain();
			plain.pbrParams1[2] *= a_tables.emissiveScale;
			constexpr std::array<std::uint32_t, kTiers> kTierFlags{ 0u, kBucketTierOne, kBucketTierTwo };
			for (std::uint32_t t = 0; t < kTiers; ++t) {
				const auto& tier = a_bucket.tiers[t];
				const std::uint64_t offset = a_offset + offsetof(BucketEntry, textures) + t * sizeof(TextureRow);
				if (tier.drawable && a_bucket.samplersBound) {
					a_uploads(a_tables.buckets, tier.row, offset);
					continue;
				}
				const TextureRow none{};
				a_uploads(a_tables.buckets, &none, sizeof(none), offset);
				plain.flags &= ~kTierFlags[t];
				if (t == 0)
					plain.instanceCount = 0;
				else
					plain.mesh[t] = kNoMesh;
			}
			a_uploads(a_tables.buckets, row, a_offset);
		}

		// Rebind the tiers whose textures moved. A superseded import still holds its old storage until then.
		void FollowRelocatedTextures(GrassTables& a_tables, Mirror& a_mirror)
		{
			DCLF_ZONE("CS.DCLF.Grass.FollowRelocatedTextures");
			std::vector<ID3D11ShaderResourceView*> moved;
			const bool complete = GpuTextures::Get().RelocatedViews(a_tables.relocationCursor, moved);
			if (complete && moved.empty())
				return;
			const ankerl::unordered_dense::set<ID3D11ShaderResourceView*> views(moved.begin(), moved.end());
			for (std::uint32_t slot = 0; slot < a_mirror.BucketSlots(); ++slot) {
				auto* bucket = a_mirror.SlotBucket(slot);
				if (!bucket)
					continue;
				bool moves = false;
				for (auto& tier : bucket->tiers) {
					if (!tier.bound)
						continue;
					const auto bound = BoundViews(tier.textures, bucket->key.pbr);
					if (complete && std::ranges::none_of(bound, [&](auto* a_view) { return a_view && views.contains(a_view); }))
						continue;
					tier.bound = false;
					moves = true;
				}
				if (moves)
					a_mirror.MarkBucket(slot);
			}
		}

		// Linear Lighting's emissive multiplier is in the rows, so a change sends the True PBR ones again.
		void FollowEmissiveScale(GrassTables& a_tables, Mirror& a_mirror)
		{
			const float scale = EmissiveUnitsOf(FrameGlobals::Current().material.contributors).scale;
			if (std::exchange(a_tables.emissiveScale, scale) == scale)
				return;
			for (std::uint32_t slot = 0; slot < a_mirror.BucketSlots(); ++slot)
				if (const auto* bucket = a_mirror.SlotBucket(slot); bucket && bucket->key.pbr)
					a_mirror.MarkBucket(slot);
		}

		const SetupPrograms::Compute kCullProgram{ "DCLF grass cull", [] {
													  ComputeProgram::Desc desc{ .source = kGrassCullShader, .constantWords = kGrassCullConstantWords };
													  if (globals::features::grassCollision.loaded)
														  desc.defines.emplace_back(L"GRASS_WIND", L"");
													  if (Diagnostics::Observe().stats)
														  desc.defines.emplace_back(L"GRASS_STATS", L"");
													  return desc;
												  } };
		const SetupPrograms::Compute kArgsProgram{ "DCLF grass arguments", [] { return ComputeProgram::Desc{ .source = kGrassArgsShader, .constantWords = kGrassArgsConstantWords }; } };
		const SetupPrograms::Compute kIndicesProgram{ "DCLF grass indices",
			[] {
				ComputeProgram::Desc desc{ .source = kGrassIndicesShader, .constantWords = kGrassIndicesConstantWords };
				if (Diagnostics::Observe().stats)
					desc.defines.emplace_back(L"GRASS_STATS", L"");
				return desc;
			} };

		// The defines the lighting functions take, as the resolve's program has them.
		const SetupPrograms::Compute kLightingProgram{ "DCLF grass lighting", [] {
														  ComputeProgram::Desc desc{ .source = kGrassLightingShader, .constantWords = kGrassLightingConstantWords };
														  for (auto* feature : Feature::GetFeatureList()) {
															  if (!feature->loaded || !feature->HasShaderDefine(RE::BSShader::Type::Grass))
																  continue;
															  const auto name = feature->GetShaderDefineName();
															  for (const std::string_view used : { "GRASS_LIGHTING", "SKYLIGHTING", "EXP_HEIGHT_FOG", "PHYSICAL_SKY", "TERRAIN_SHADOWS", "CLOUD_SHADOWS" })
																  if (name == used)
																	  desc.defines.emplace_back(std::wstring(name.begin(), name.end()), L"");
														  }
														  return desc;
													  } };

		std::shared_ptr<void> Setup(const Api::SceneResourcesSetup& a_setup)
		{
			auto tables = std::make_shared<GrassTables>();
			tables->cull = kCullProgram.Get();
			tables->args = kArgsProgram.Get();
			tables->copyIndices = kIndicesProgram.Get();
			tables->lighting = kLightingProgram.Get();
			const std::uint32_t instances = kInitialInstances;
			// Instance tables grow by a quarter, not to a power of two. Large lists reach millions of instances at 72 bytes each.
			auto make = [](std::uint32_t a_units, std::uint32_t a_unitBytes, bool a_uav, const char* a_name, org::services::GrowthPolicy a_policy = {},
							std::optional<org::services::ShrinkPolicy> a_shrink = std::nullopt) {
				return Draws::MakeVersioned(Draws::CreateWords(std::uint64_t(a_units) * a_unitBytes / 4, a_uav, a_name), { .extent = { 0, a_unitBytes, 4 }, .policy = a_policy, .shrink = a_shrink });
			};
			constexpr auto instanceGrowth = Draws::TableSizes::kGrassInstances.Growth();
			constexpr auto instanceShrink = Draws::TableSizes::kGrassInstances.Shrink();
			tables->instances = make(instances, sizeof(Instance), false, "cs.dclf.grass-instances", instanceGrowth, instanceShrink);
			tables->owners = make(instances, 4, false, "cs.dclf.grass-owners", instanceGrowth, instanceShrink);
			tables->frame = make(instances, sizeof(InstanceFrame), true, "cs.dclf.grass-frame", instanceGrowth, instanceShrink);
			tables->visible = make(instances, kVisibleUnitBytes, true, "cs.dclf.grass-visible", instanceGrowth, instanceShrink);
			tables->shapes = make(kInitialShapes, sizeof(ShapeRow), false, "cs.dclf.grass-shapes");
			tables->buckets = make(kMaxBuckets, sizeof(BucketEntry), false, "cs.dclf.grass-buckets");
			tables->meshes = make(kInitialMeshes, sizeof(MeshRow), false, "cs.dclf.grass-meshes");
			tables->draw = Draws::CreateWords(sizeof(DrawRow) / 4, false, "cs.dclf.grass-draw");
			tables->draws = Draws::CreateWords(kDrawsBytes / 4, true, "cs.dclf.grass-draws");
			tables->light = Draws::CreateWords(kLightTableBytes / 4, true, "cs.dclf.grass-light");
			tables->indexArena = make(kInitialArenaIndices / kArenaUnitIndices, 4, true, "cs.dclf.grass-indices");
			auto device = a_setup.device;
			// The versioned tables' refs are made here only to check that refs can be made. Each frame's draw row carries the real ones.
			auto refOf = [&](org::Buffer& a_buffer) { return RenderGraph::DeclaredRefOf(device, a_buffer); };
			tables->drawRef = refOf(*tables->draw);
			tables->lightRef = refOf(*tables->light);
			bool addressed = tables->drawRef && tables->lightRef;
			for (const auto* table : { &tables->instances, &tables->owners, &tables->frame, &tables->visible, &tables->shapes, &tables->buckets, &tables->meshes, &tables->indexArena })
				addressed = addressed && static_cast<bool>(refOf(*(*table)->Get()));
			if (!addressed)
				::RenderGraph::Fatal("Drawcall Limit Fix", "grass's tables have no buffer view ref");
			if (Diagnostics::Observe().stats && RenderGraphRuntime::Get().Host()) {
				auto counts = std::make_shared<GrassCounts>();
				counts->readback = org::RunReadback::CreateRegions("cs.dclf.grass-counts-readback", sizeof(DrawsHeader), Draws::kReadbackRanges,
					RenderGraph::FatalHandler("Drawcall Limit Fix"));
				counts->filled.assign(counts->readback->Regions(), 0u);
				tables->counts = std::move(counts);
			}
			return tables;
		}

		void RegisterGraph(const Api::SceneResourcesGraph& a_graph)
		{
			const auto& tables = a_graph.State<GrassTables>();
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-instances"), tables.instances);
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-owners"), tables.owners);
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-frame"), tables.frame);
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-visible"), tables.visible);
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-shapes"), tables.shapes);
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-buckets"), tables.buckets);
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-meshes"), tables.meshes);
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-draw"), tables.draw);
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-draws"), tables.draws);
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-light"), tables.light);
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.grass-indices"), tables.indexArena);
		}

		/**
		 * @brief The four tables with a row per instance slot. New ones get every instance from the mirror again, which is a long upload for the
		 * thread that renders. So they shrink while a load's hold keeps the loading menu open: the old place's grass is gone then, and no frame
		 * shows the upload. In play they shrink only when at most a quarter is used, which leaves little to upload.
		 */
		void RequireInstances(Draws::GrowthBuild& a_build, const GrassTables& a_tables, std::uint64_t a_need)
		{
			constexpr auto& rule = Draws::TableSizes::kGrassInstances;
			auto& set = Draws::SceneBufferSet::Get();
			const bool held = Scene::FrameView::LoadingMenuOpen() && !Scene::FrameView::IsLoadingScreenUp();
			const auto units = set.Units(a_build, a_tables.instances);
			const bool shrink = (held || a_need <= units / 4) && rule.Low(units, a_need) && SceneRenderer::PooledBackings::RoomFor(rule.Fresh(a_need) * kInstanceSlotBytes);
			for (const auto* table : { &a_tables.instances, &a_tables.owners, &a_tables.frame, &a_tables.visible })
				set.Require(a_build, *table, Draws::TableSizes::Ask(set.Units(a_build, *table), a_need, shrink));
		}

		// Never below the first capacity. Shrinking in an interior left the first exterior commits unable to fit grass, so none drew.
		// The floors cost about 17 MB.
		void Require(const Api::SceneResourcesRequirements& a_requirements)
		{
			const auto& tables = a_requirements.State<GrassTables>();
			const auto& inputs = a_requirements.inputs;
			auto& set = Draws::SceneBufferSet::Get();
			const auto floor = [&](std::uint32_t a_input, std::uint32_t a_initial) { return std::max<std::uint64_t>(inputs[a_input], a_initial); };
			RequireInstances(a_requirements.build, tables, floor(kInstanceSlotsInput, kInitialInstances));
			set.Require(a_requirements.build, tables.shapes, floor(kShapeSlotsInput, kInitialShapes));
			set.Require(a_requirements.build, tables.buckets, kMaxBuckets);
			set.Require(a_requirements.build, tables.meshes, floor(kMeshSlotsInput, kInitialMeshes));
			set.Require(a_requirements.build, tables.indexArena, (floor(kArenaIndicesInput, kInitialArenaIndices) + kArenaUnitIndices - 1) / kArenaUnitIndices);
		}

		void PostInputs(std::span<std::uint32_t> a_words)
		{
			const auto& mirror = RenderMirror();
			a_words[kInstanceSlotsInput] = mirror.InstanceSlots();
			a_words[kShapeSlotsInput] = mirror.ShapeSlots();
			a_words[kBucketSlotsInput] = mirror.BucketSlots();
			a_words[kMeshSlotsInput] = mirror.MeshSlots();
			a_words[kArenaIndicesInput] = mirror.IndexArenaWanted();
		}

		void Latched(Api::SceneResourcesLatch& a_latch)
		{
			const auto& tables = a_latch.State<GrassTables>();
			a_latch.Latch(tables.draw, sizeof(DrawRow));
			a_latch.Latch(tables.draws, sizeof(DrawsHeader));
		}

		/** @brief The R16 indices the named index arena holds. */
		std::uint32_t ArenaIndices(const Draws::NamedVersions& a_sealed, const GrassTables& a_tables)
		{
			return static_cast<std::uint32_t>(std::min<std::uint64_t>(a_sealed.Of(*a_tables.indexArena).units * kArenaUnitIndices, kNoIndices));
		}

		bool Fits(const Draws::NamedVersions& a_sealed, const Mirror& a_mirror, const GrassTables& a_tables)
		{
			const std::uint64_t instances = std::min({ a_sealed.Of(*a_tables.instances).units, a_sealed.Of(*a_tables.owners).units, a_sealed.Of(*a_tables.frame).units,
				a_sealed.Of(*a_tables.visible).units });
			return a_mirror.InstanceSlots() <= instances && a_mirror.ShapeSlots() <= a_sealed.Of(*a_tables.shapes).units &&
			       a_mirror.BucketSlots() <= a_sealed.Of(*a_tables.buckets).units &&
			       a_mirror.MeshSlots() <= a_sealed.Of(*a_tables.meshes).units && a_mirror.IndexArenaEnd() <= ArenaIndices(a_sealed, a_tables);
		}

		/** @brief Tells the streaming worker which textures grass draws, so it asks for their resolution. */
		void PublishViews(Mirror& a_mirror)
		{
			auto views = std::make_shared<TextureFeedback::GrassViews>(std::size_t(a_mirror.BucketSlots()) * kTiers);
			for (std::uint32_t slot = 0; slot < a_mirror.BucketSlots(); ++slot)
				if (const auto* bucket = a_mirror.SlotBucket(slot))
					for (std::uint32_t t = 0; t < kTiers; ++t)
						if (bucket->meshes[t])
							std::ranges::copy(OwnViews(bucket->tiers[t].textures), (*views)[slot * kTiers + t].begin());
			TextureFeedback::PublishGrassViews(std::move(views));
		}

		// A new backing's contents are undefined, and GrassIndicesCS copies from every row up to its capacity, also in a frame that draws
		// no grass. Rows from a_first on are made empty while the backing has no sent rows, so the copy never loads through an index ref left
		// in the memory: a garbage heap slot can lose the device.
		void ClearUnsentMeshes(const Draws::NamedVersions& a_sealed, const GrassTables& a_tables, Draws::LatchedUploads& a_uploads, std::uint32_t a_first)
		{
			const auto& meshes = a_sealed.Of(*a_tables.meshes);
			if (a_tables.filled[4].Holds(meshes) || meshes.units <= a_first)
				return;
			const std::vector<MeshRow> none(meshes.units - a_first);
			a_uploads(a_tables.meshes, none.data(), none.size() * sizeof(MeshRow), std::uint64_t(a_first) * sizeof(MeshRow));
		}

		// What a bucket has no textures for yet is not drawn (SendBucket) and is retried at the next commit. A tier whose texture only
		// changed its window draws the old one until the new one binds.
		void SendChanges(const Draws::NamedVersions& a_sealed, Mirror& a_mirror, GrassTables& a_tables, Draws::LatchedUploads& a_uploads)
		{
			auto& filled = a_tables.filled;
			const auto& instances = a_sealed.Of(*a_tables.instances);
			const auto& owners = a_sealed.Of(*a_tables.owners);
			const auto& shapes = a_sealed.Of(*a_tables.shapes);
			const auto& buckets = a_sealed.Of(*a_tables.buckets);
			const auto& meshes = a_sealed.Of(*a_tables.meshes);
			if (!filled[0].Holds(instances) || !filled[1].Holds(owners) || !filled[2].Holds(shapes) || !filled[3].Holds(buckets) || !filled[4].Holds(meshes))
				a_mirror.MarkAllChanged();
			ClearUnsentMeshes(a_sealed, a_tables, a_uploads, a_mirror.MeshSlots());
			for (const std::uint32_t slot : std::exchange(a_tables.unbound, {}))
				a_mirror.MarkBucket(slot);
			FollowRelocatedTextures(a_tables, a_mirror);
			FollowEmissiveScale(a_tables, a_mirror);
			Mirror::Changes changes;
			a_mirror.TakeChanges(changes, ArenaIndices(a_sealed, a_tables));
			if (const auto waiting = a_mirror.IndexArenaMisses(); waiting != std::exchange(a_tables.arenaWaiting, waiting) && waiting)
				logger::info("[DCLF] grass: {} meshes are not drawn until the index arena has grown from {} to {} indices", waiting,
					ArenaIndices(a_sealed, a_tables), a_mirror.IndexArenaWanted());
			for (const auto& [first, count] : changes.freedRanges) {
				const std::vector<std::uint32_t> none(count, ~0u);
				a_uploads(a_tables.owners, none.data(), none.size() * 4, std::uint64_t(first) * 4);
			}
			for (const std::uint32_t slot : changes.shapes) {
				const auto& row = a_mirror.SlotRow(slot);
				a_uploads(a_tables.shapes, &row, sizeof(row), std::uint64_t(slot) * sizeof(ShapeRow));
				const auto* records = a_mirror.SlotInstances(slot);
				if (!records || records->empty())
					continue;
				a_uploads(a_tables.instances, records->data(), records->size() * sizeof(Instance), std::uint64_t(row.firstInstance) * sizeof(Instance));
				const std::vector<std::uint32_t> owner(records->size(), slot);
				a_uploads(a_tables.owners, owner.data(), owner.size() * 4, std::uint64_t(row.firstInstance) * 4);
			}
			for (const std::uint32_t mesh : changes.meshes) {
				const auto& row = a_mirror.MeshSlotRow(mesh);
				Diagnostics::NoteMeshRowSent("grass", mesh, a_mirror.MeshIn(mesh));
				a_uploads(a_tables.meshes, &row, sizeof(row), std::uint64_t(mesh) * sizeof(MeshRow));
			}
			for (const std::uint32_t slot : changes.buckets) {
				const std::uint64_t offset = std::uint64_t(slot) * sizeof(BucketEntry);
				auto* bucket = a_mirror.SlotBucket(slot);
				if (!bucket) {
					const BucketEntry none{};
					a_uploads(a_tables.buckets, &none, sizeof(none), offset);
					continue;
				}
				if (!BindBucket(*bucket)) {
					a_tables.unbound.push_back(slot);
					++a_tables.unboundBuckets;
				}
				SendBucket(*bucket, a_tables, a_uploads, offset);
			}
			for (std::size_t i = 0; const auto* named : { &instances, &owners, &shapes, &buckets, &meshes })
				filled[i++].Filled(*named);
			if (!changes.buckets.empty() && TextureStreaming::Enabled())
				PublishViews(a_mirror);
			a_tables.shapesSent += changes.shapes.size();
			a_tables.bucketsSent += changes.buckets.size();
		}

		bool BindCollision(OwnedRow<DrawRow>& a_row)
		{
			static constexpr std::string_view kIds[] = { GrassShared::kCollisionGraphId };
			std::uint32_t index = 0;
			return Extensions::DeclaredTextureIndex(Extensions::GraphTextureReader::Grass, 0, "grass collision", kIds, index) &&
			       a_row.Bind(&DrawRow::collisionIndex, GpuTextures::Binding{ .index = index });
		}

		// Without the tile mask every tile counts as active.
		void BindCollisionMask(OwnedRow<DrawRow>& a_row)
		{
			static constexpr std::string_view kIds[] = { GrassShared::kCollisionTileMaskGraphId };
			std::uint32_t index = 0;
			if (Extensions::DeclaredTextureIndex(Extensions::GraphTextureReader::Grass, 2, "grass collision tiles", kIds, index))
				a_row.Bind(&DrawRow::collisionMaskIndex, GpuTextures::Binding{ .index = index });
			else
				a_row.Unbind(&DrawRow::collisionMaskIndex, DescriptorIndex::Sentinel(~0u));
		}

		bool BindWrapSampler(OwnedRow<DrawRow>& a_row, GrassTables& a_tables)
		{
			auto& sampler = a_tables.wrapSampler;
			if (!sampler) {
				D3D11_SAMPLER_DESC desc{};
				desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
				desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
				desc.MaxLOD = D3D11_FLOAT32_MAX;
				sampler = ShaderBindings::CreateSamplerFromD3D11(desc);
			}
			return a_row.Bind(&DrawRow::wrapSampler, GpuTextures::Binding{ .index = sampler.Index(), .owner = sampler.Owner() });
		}

		bool BindFrameTextures(OwnedRow<DrawRow>& a_row, GrassTables& a_tables)
		{
			if (!BindWrapSampler(a_row, a_tables))
				return false;
			BindCollisionMask(a_row);
			static auto* shadowsOnGrass = CS_ENGINE_READ(Ini, RecordTime, RE::GetINISetting("bShadowsOnGrass:Display"));
			ID3D11ShaderResourceView* mask = DefaultView(Placeholder::White);
			bool engineMask = false;
			if ((!shadowsOnGrass || shadowsOnGrass->GetBool()) && CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)) {
				mask = reinterpret_cast<ID3D11ShaderResourceView*>(CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kSHADOW_MASK].SRV);
				engineMask = true;
			}
			// The engine's mask is written this frame, so bind its graph texture rather than the view.
			std::uint32_t maskIndex = 0;
			if (engineMask && Extensions::EngineTargetTextureIndex(Extensions::GraphTextureReader::Grass, 1, "grass shadow mask", mask,
								  Extensions::ShadowMaskGraphTextureIds(), maskIndex)) {
				if (!a_row.Bind(&DrawRow::shadowMaskIndex, GpuTextures::Binding{ .index = maskIndex }))
					return false;
			} else if (!Bind(a_row, &DrawRow::shadowMaskIndex, mask)) {
				return false;
			}
			GrassShared::Collision collision;
			if (GrassShared::LatestCollision(collision) && BindCollision(a_row))
				a_row.Plain().collision = collision.perFrame;
			else
				a_row.Unbind(&DrawRow::collisionIndex, DescriptorIndex::Sentinel(~0u));
			return true;
		}

		// Every depth commit zeroes the header and both count arrays before the cull appends to them, so no pass that may not run
		// owns the reset.
		void WriteDrawRow(const Draws::NamedVersions& a_sealed, const Mirror& a_mirror, GrassTables& a_tables, Draws::LatchedUploads& a_uploads, bool a_draw,
			std::uint32_t a_frame)
		{
			OwnedRow<DrawRow> owned;
			auto& row = owned.Plain();
			row.instances = DCLF::RefOf(a_sealed.Of(*a_tables.instances));
			row.shapes = DCLF::RefOf(a_sealed.Of(*a_tables.shapes));
			row.buckets = DCLF::RefOf(a_sealed.Of(*a_tables.buckets));
			row.meshes = DCLF::RefOf(a_sealed.Of(*a_tables.meshes));
			row.owners = DCLF::RefOf(a_sealed.Of(*a_tables.owners));
			row.frame = DCLF::RefOf(a_sealed.Of(*a_tables.frame));
			row.visible = DCLF::RefOf(a_sealed.Of(*a_tables.visible));
			row.light = a_tables.lightRef;
			row.feedback = TextureFeedback::Ref();
			row.indexArena = DCLF::RefOf(a_sealed.Of(*a_tables.indexArena));
			SampleWind(row.windVector);
			// Each render's time is its own game time's, and the previous is what the last render drew. New tables start without motion.
			if (const auto last = std::exchange(a_tables.timeFrame, a_frame); last != a_frame) {
				const float now = WindTimeBase();
				a_tables.prevTimeBase = last == ~0u ? now : a_tables.timeBase;
				a_tables.timeBase = now;
				// Grass Optimizations' cull applies the grass wind, so without it grass keeps the engine's.
				const float eye[3]{ Taken(kCameraPosition), Taken(kCameraPosition + 1), Taken(kCameraPosition + 2) };
				a_tables.wind = {};
				a_tables.windy = GrassShared::Settings().valid && GrassShared::StepWind(eye, a_tables.timeBase - a_tables.prevTimeBase, a_tables.wind);
			}
			WriteWind(a_tables, row);
			row.timeBase = a_tables.timeBase;
			row.prevTimeBase = a_tables.prevTimeBase;
			row.fadeNow = a_mirror.FadeClock();
			static const float fadeIn = IniFloat("fGrassFadeInTime:Grass", 0.0f);
			row.fadeInTimeRcp = fadeIn > 0.0f ? 1.0f / fadeIn : 1e6f;
			SampleLight(row);
			const bool sampled = SampleCull(row) && BindFrameTextures(owned, a_tables);
			if (a_draw && sampled && a_tables.sentInstanceSlots) {
				row.instanceSlots = a_tables.sentInstanceSlots;
				row.shapeSlots = a_tables.sentShapeSlots;
				row.bucketSlots = a_tables.sentBucketSlots;
			}
			a_uploads(a_tables.draw, owned, 0);
			const DrawsHeader header{};
			a_uploads(a_tables.draws, &header, sizeof(header), 0);
			static const std::vector<std::uint32_t> zeroCounts(2 * kMaxDrawSlots, 0u);
			a_uploads(a_tables.draws, zeroCounts.data(), zeroCounts.size() * 4, kCountsOffset);
			if (row.instanceSlots)
				a_tables.ready.store(true, std::memory_order_release);
		}

		// Whether every table's current version holds the rows sent so far. A version made since then holds undefined memory, and a smaller one
		// may have no room for the last sent instances in the tables the GPU fills.
		bool HoldsSentRows(const Draws::NamedVersions& a_sealed, const GrassTables& a_tables)
		{
			const auto& filled = a_tables.filled;
			return filled[0].Holds(a_sealed.Of(*a_tables.instances)) && filled[1].Holds(a_sealed.Of(*a_tables.owners)) &&
			       filled[2].Holds(a_sealed.Of(*a_tables.shapes)) && filled[3].Holds(a_sealed.Of(*a_tables.buckets)) &&
			       filled[4].Holds(a_sealed.Of(*a_tables.meshes)) &&
			       a_tables.sentInstanceSlots <= std::min(a_sealed.Of(*a_tables.frame).units, a_sealed.Of(*a_tables.visible).units);
		}

		// When the mirror outgrows the tables, it keeps its changes and the commit draws the last sent state until growth is adopted.
		// A table that was replaced and is outgrown again before a commit fit has no sent state, so that commit draws nothing.
		void UploadGrass(const Draws::NamedVersions& a_sealed, Mirror& a_mirror, GrassTables& a_tables, Draws::LatchedUploads& a_uploads,
			std::vector<std::shared_ptr<const void>>& a_owners, bool a_owned, std::uint32_t a_frame)
		{
			a_tables.ready.store(false, std::memory_order_release);
			if (!a_tables.instances)
				return;
			a_mirror.FollowMoves();
			const bool fits = Fits(a_sealed, a_mirror, a_tables);
			if (fits) {
				for (auto& owner : a_mirror.TakeRetired())
					a_owners.push_back(std::move(owner));
				SendChanges(a_sealed, a_mirror, a_tables, a_uploads);
				a_tables.sentInstanceSlots = a_mirror.InstanceSlots();
				a_tables.sentShapeSlots = a_mirror.ShapeSlots();
				a_tables.sentBucketSlots = a_mirror.BucketSlots();
			} else {
				ClearUnsentMeshes(a_sealed, a_tables, a_uploads, 0);
				++a_tables.outgrown;
			}
			++a_tables.uploads;
			WriteDrawRow(a_sealed, a_mirror, a_tables, a_uploads, a_owned && HoldsSentRows(a_sealed, a_tables), a_frame);
		}

		void Commit(const Api::CommitContext& a_commit)
		{
			if (a_commit.kind != Api::CommitKind::Depth)
				return;
			auto* tables = TablesOf(a_commit.scene);
			if (!tables)
				return;
			auto& mirror = RenderMirror();
			const bool owned = IndirectDraws::Get().DrawFamilyOwned(Api::DrawFamily::Grass);
			UploadGrass(a_commit.adopted, mirror, *tables, *a_commit.latched, a_commit.executionOwners, owned, a_commit.frame);
			// Nothing else draws grass, so what cannot draw here leaves a visible hole.
			if (owned && mirror.InstanceSlots() && !tables->ready.load(std::memory_order_acquire))
				Diagnostics::Notify(GrassMissed{ a_commit.frame, mirror.InstanceSlots(), a_commit.adopted.Of(*tables->instances).units, mirror.BucketSlots(),
					a_commit.adopted.Of(*tables->buckets).units, mirror.ShapeSlots(), a_commit.adopted.Of(*tables->shapes).units, mirror.MeshSlots(),
					a_commit.adopted.Of(*tables->meshes).units });
		}
	}

	GrassTables* TablesOf(const Draws::SceneBuffers& a_scene)
	{
		return Extensions::SceneResourcesOf<GrassTables>(a_scene, tablesId);
	}

	std::shared_ptr<GrassTables> SharedTablesOf(const Draws::SceneBuffers& a_scene)
	{
		return Extensions::SharedSceneResourcesOf<GrassTables>(a_scene, tablesId);
	}

	float TakenFadeClock()
	{
		return Taken(kFadeClock);
	}

	Api::SceneResourcesId TablesId()
	{
		return tablesId;
	}

	void RegisterTables(Api::InstallContext& a_context)
	{
		gameSlot = a_context.RegisterFrameGlobals({ .name = "grass", .floats = kGameValues, .capture = &CaptureGameValues });
		tablesId = a_context.RegisterSceneResources({ .name = "grass", .setup = &Setup, .registerGraph = &RegisterGraph, .require = &Require, .postInputs = &PostInputs, .inputWords = kInputWords, .latched = &Latched });
		a_context.RegisterCommitHook({ .name = "grass", .commit = &Commit });
	}
}
