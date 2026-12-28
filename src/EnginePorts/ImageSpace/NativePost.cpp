// The native post chain: the HDR effect, the end-of-frame effects, the pre-tonemap composites and RenderWorldPostProcess's body.
//
// It reads the game through its snapshot (ImageSpaceFrame), taken at Renderer::Begin (read point A) and at RenderWorldPostProcess's
// place (read point B), and keeps CS's post state (the parities and the adapted luminance). The engine's containers are not called:
// CS stages the steps from the snapshot.
//
// The globals are SE/AE pairs.

#include "EnginePorts/ImageSpace/NativePost.h"
#include "EnginePorts/ImageSpace/ChainSteps.h"
#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/Draws.h"
#include "EnginePorts/ImageSpace/Hooks.h"
#include "EnginePorts/ImageSpace/ImageSpace.h"
#include "EnginePorts/ImageSpace/ImageSpaceBlock.h"
#include "EnginePorts/ImageSpace/MenuSteps.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"
#include "EnginePorts/ImageSpace/StartSteps.h"
#include "EnginePorts/ImageSpace/StepSource.h"
#include "EnginePorts/ImageSpace/Steps.h"
#include "EnginePorts/ImageSpace/WorldSteps.h"
#include "EnginePorts/Skeleton/Skeleton.h"
#include "EnginePorts/TonemapAnchor.h"
#include "Features/HDRDisplay.h"
#include "Features/PostProcessing.h"
#include "Features/ScreenshotFeature.h"
#include "Features/Upscaling.h"
#include "Features/VolumetricLighting/VolumetricLightingPasses.h"
#include "Globals.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/PostChain.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/Native/EngineAccess.h"
#include "RenderGraph/Native/RenderScene.h"
#include "RenderGraph/Native/RenderThread.h"
#include "ShaderTools/LegacyGraphicsCompatibility.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"
#include "State.h"
#include "Utils/Game.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace RenderGraph::Engine::ImageSpace
{
	Frame::OneShot& NativePost::SaveShot()
	{
		static Frame::OneShot shot("the save screenshot's copy",
			[] { return FrameAnchors::EngineTexture(FrameAnchors::Colour(RE::RENDER_TARGET::kSAVE_GAME_SCREENSHOT)).Version(); });
		return shot;
	}

	namespace NativePost
	{
		namespace
		{
			// Code constants of the engine's formulas (AE's).
			constexpr float kFilmicBias = 0.004f;
			constexpr float kFilmicA = 6.2f;
			constexpr float kFilmicB = 0.5f;
			constexpr float kFilmicC = 1.7f;
			constexpr float kFilmicD = 0.06f;
			constexpr float kFilmicPower = -2.2f;
			constexpr float kAdaptRate = 0.01f;
			constexpr float kBlurCameraRate = 0.01f;
			constexpr float kAdaptFrames = 30.0f;
			constexpr float kAdaptMaxStep = 1.0f / 6.0f;  // the engine's longest update (BSTimer's clamp after a load)
			constexpr float kBlurCentre = 7.0f;
			constexpr float kDofNoRange = -1.0e8f;
			// The depth of field's compute blur shaders' thread groups (ISBlurCS.hlsl's GRIDSIZE_X and GRIDSIZE_Y for 112 and 113).
			constexpr std::uint32_t kDofGridX = 480, kDofGridY = 270;
			constexpr float kGetHitTurn = 0.0017453278f;  // the timer to the double vision's angle (SE: / 3600 * 2 pi)
			constexpr float kGetHitRadius = 2.0f;         // get hit's blurs take radius 2's weights
			constexpr float kWorldMapTexel = 0.5f;        // the world map's texel row scale

			/** @brief The full-screen blur's reset camera values (AE 388561): Main::RenderWorld stores them when there is no world camera. */
			constexpr float kBlurCameraReset = 1.0f;

			/** @brief The effect in the manager's slot a_slot, or 0. */
			std::uintptr_t EffectAt(std::uint32_t a_slot)
			{
				auto* manager = RE::ImageSpaceManager::GetSingleton();
				return manager && a_slot < manager->effects.free_idx() ? reinterpret_cast<std::uintptr_t>(manager->effects[static_cast<std::uint16_t>(a_slot)]) : 0;
			}

			/** @brief The render frame's drawn camera. A world frame without one is fatal. */
			const Snapshot::CameraView& MainCamera()
			{
				const auto& drawn = Snapshot::FrameCamera::View();
				if (!drawn.valid)
					RenderGraph::Fatal("ImageSpace", "post chain: the render frame has no main camera");
				return drawn;
			}

			/**
			* @brief Main::RenderWorld's camera test for the full-screen blur (inlined in AE 107142, SE 100424 calls it), once per render from the
			* snapshot's main camera. The camera moved when a part of its position, or of its rotation's diagonal, changed by more than
			* kBlurCameraRate of its last value, in the direction away from zero. A change towards zero does not count, as in the engine, so the
			* blur's strength matches. The engine runs the test only while a_gate holds, and its blur reads the result.
			*/
			void StepBlurCamera(const Snapshot::CameraView* a_camera, bool a_gate)
			{
				auto& r = R();
				if (!a_gate)
					return;
				if (!a_camera || !a_camera->valid) {
					r.blurRotation = { kBlurCameraReset, kBlurCameraReset, kBlurCameraReset };
					r.blurMoved = false;
					return;
				}
				const std::array<float, 3> position{ a_camera->position.x, a_camera->position.y, a_camera->position.z };
				const std::array<float, 3> rotation{ a_camera->rotation.entry[0][0], a_camera->rotation.entry[1][1], a_camera->rotation.entry[2][2] };
				bool moved = false;
				for (std::size_t i = 0; i < 3; ++i)
					moved = moved || (position[i] - r.blurPosition[i]) / r.blurPosition[i] > kBlurCameraRate || (rotation[i] - r.blurRotation[i]) / r.blurRotation[i] > kBlurCameraRate;
				r.blurMoved = moved;
				r.blurPosition = position;
				r.blurRotation = rotation;
			}

			/** @brief Where a param effect's constant ids land in PS b2 (the shader's table), as NativeSteps::BuildRows places them. */
			struct RowTable
			{
				bool made = false;
				std::uint32_t count = 0;
				std::array<std::uint8_t, 64> offsets{};
			};

			/** @brief Taken from the effect's shader on first use. A shader with explicit rows (+0x1A0) has none. */
			const RowTable& TableOf(std::size_t a_effect)
			{
				static std::array<RowTable, kEffects.size()> tables{};
				auto& table = tables[a_effect];
				if (table.made)
					return table;
				const auto* shader = ShaderOf(a_effect);
				if (!shader)
					return table;
				const auto* base = reinterpret_cast<const std::byte*>(shader);
				table.made = true;
				if (*reinterpret_cast<const bool*>(base + 0x1A0))
					return table;
				const auto count = *reinterpret_cast<const std::uint32_t*>(base + 0x160);
				const auto* pixel = NativeSteps::PixelShaderOf(*shader);
				if (!pixel || count > table.offsets.size())
					RenderGraph::Fatal("ImageSpace", fmt::format("post chain: {} has no constant table CS can read", kEffects[a_effect].effectName));
				table.count = count;
				for (std::uint32_t id = 0; id < count; ++id)
					table.offsets[id] = static_cast<std::uint8_t>(pixel->constantTable[id]);
				return table;
			}

			/**
			* @brief The sample taps the HDR effects' constructors write once and the shaders read: ISHDRDownSample4's four (ids a_first on,
			* +-1 texel, weight 1/4) and ISHDRDownSample16's sixteen (a 4x4 grid at +-0.5 and +-1.5 texels, weight 1/16).
			*/
			void SetTaps(NativeSteps::Rows& a_rows, std::uint32_t a_first, bool a_sixteen)
			{
				if (!a_sixteen) {
					constexpr std::array<std::array<float, 2>, 4> kTaps{ { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } } };
					for (std::uint32_t t = 0; t < 4; ++t)
						SetId(a_rows, a_first + t, kTaps[t][0], kTaps[t][1], 0.25f);
					return;
				}
				for (std::uint32_t t = 0; t < 16; ++t)
					SetId(a_rows, a_first + t, static_cast<float>(t % 4) - 1.5f, static_cast<float>(t / 4) - 1.5f, 0.0625f);
			}

			/** @brief The bloom blur's tap table for radius a_radius (7 is the most): 15 float4 rows, x the offset in texels, z the weight. */
			std::array<std::array<float, 4>, 15> BlurTaps(std::int32_t a_radius, float a_fraction, bool a_vertical, float a_texel)
			{
				// ImageSpaceEffectBlur::UpdateParams (AE 108558): each tap's weight interpolates between the tables of radius - 1 and radius.
				const auto high = (std::min)(a_radius, 7);
				const auto low = (std::max)(a_radius - 1, 1);
				const auto weight = [&](std::int32_t a_r, std::uint32_t a_tap) {
					return *reinterpret_cast<const float*>(G().blurWeights + a_r * 0xF0 + a_tap * 16);
				};
				std::array<std::array<float, 4>, 15> taps{};
				for (std::uint32_t tap = 0; tap < 15; ++tap) {
					const float low_ = weight(low, tap);
					const float w = (weight(high, tap) - low_) * a_fraction + low_;
					const float offset = (static_cast<float>(tap) - kBlurCentre) * a_texel;
					taps[tap] = a_vertical ? std::array<float, 4>{ 0.0f, offset, w, 0.0f } : std::array<float, 4>{ offset, 0.0f, w, 0.0f };
				}
				return taps;
			}

			/** @brief The HDR effect's tonemap rows and the adaptation's rate row (ImageSpaceEffectHDR::UpdateParams, AE 107185). */
			void HdrParams(const ImageSpaceFrame& a_f, NativeSteps::Rows& a_tonemap, bool a_fade, NativeSteps::Rows* a_adapt)
			{
				if (a_fade)
					SetId(a_tonemap, 4, a_f.Mod(RE::ImageSpaceModData::kFadeR), a_f.Mod(RE::ImageSpaceModData::kFadeG), a_f.Mod(RE::ImageSpaceModData::kFadeB), a_f.Mod(RE::ImageSpaceModData::kFadeAmount));
				float white = 0.0f;
				if (!a_f.filmic) {
					const float scale = a_f.reinhardWhite * a_f.base.hdr.white;
					white = 1.0f / (scale * scale);
				} else {
					const float x = (std::max)(a_f.filmicWhite * a_f.base.hdr.white - kFilmicBias, 0.0f);
					white = std::pow(((x * kFilmicA + kFilmicB) * x) / ((x * kFilmicA + kFilmicC) * x + kFilmicD), kFilmicPower);
				}
				SetId(a_tonemap, 0, 0.0f);
				SetId(a_tonemap, 1, a_f.base.hdr.receiveBloomThreshold, white, a_f.filmic ? 1.0f : 0.0f, 0.0f);
				SetId(a_tonemap, 2, a_f.saturationBoost + a_f.base.cinematic.saturation, 0.0f, a_f.base.cinematic.contrast + a_f.contrastBoost, a_f.base.cinematic.brightness + a_f.brightnessBoost);
				SetId(a_tonemap, 3, a_f.base.tint.color.red, a_f.base.tint.color.green, a_f.base.tint.color.blue, a_f.base.tint.amount);
				if (!a_adapt)
					return;
				// The engine adapts once a frame by that frame's time (shader timer 1), or by fConstHDRAdaptTimerForMenu while a menu pauses
				// the game. Native's render thread renders a snapshot more than once: each render adapts by its own wall time, so the eye
				// adapts in the same seconds however often the snapshot renders.
				const float frameTime = Native::RenderThread::Running() ? (std::min)(Snapshot::Render().delta, kAdaptMaxStep) : a_f.frameTime;
				const float dt = (a_f.menu ? a_f.menuTimer : frameTime) * kAdaptFrames;
				const float speed = a_f.adaptSpeed * a_f.base.hdr.eyeAdaptSpeed;
				const float strong = std::pow((std::max)(1.0f - (kAdaptRate / (a_f.adaptStrength * a_f.base.hdr.eyeAdaptStrength)) * speed, 0.0f), dt);
				const float plain = std::pow((std::max)(1.0f - speed * kAdaptRate, 0.0f), dt);
				SetId(*a_adapt, 0, 0.0f);
				SetId(*a_adapt, 2, 0.0f, 0.0f, 1.0f - plain, 1.0f - strong);
			}

			/**
			* @brief The HDR effect's steps (ImageSpaceEffectHDR::Render, AE 107183): the adaptation reset, the downsample, the
			* luminance levels, the last level or its light adaptation, the bloom of the frame's radius and the tonemap. Advances a_state.
			*/
			std::vector<NativeStep> HdrSteps(const HdrPlace& a_place, const ImageSpaceFrame& a_f, PostState& a_state, std::uint32_t a_levels)
			{
				ZoneScopedN("CS.PostNative.HdrSteps");
				using E = Effects;
				std::vector<NativeStep> steps;
				const auto hdrStep = [&](E::ImageSpaceEffectEnum a_effect, std::uint32_t a_parity, std::uint32_t a_level = 0, std::optional<bool> a_last = std::nullopt) {
					const auto step = *HdrStepOf(a_place, a_effect, a_parity, a_level, a_levels, a_last);
					return Step(step.key.scope, step.key.effect, step.key.variant, step.group);
				};
				const bool fade = a_f.Mod(RE::ImageSpaceModData::kFadeAmount) > 0.0f;
				const auto tonemapEffect = fade ? E::ISHDRTonemapBlendCinematicFade : E::ISHDRTonemapBlendCinematic;
				auto tonemap = hdrStep(tonemapEffect, 0);
				auto adaptRows = RowsOf(EffectIndex(E::ISHDRDownSample16LightAdapt));
				HdrParams(a_f, tonemap.rows, fade, &adaptRows);
				// UpdateParams clears the adaptation while it is off, and Render on the reset edge.
				if (a_f.adaptOff || a_state.resetPending) {
					a_state.adapted = false;
					a_state.resetPending = false;
				}
				{
					auto down = hdrStep(E::ISHDRDownSample4, 0);
					const auto [w, h] = InputExtent(down.key, 0);
					SetId(down.rows, 0, 1.0f);
					SetId(down.rows, 1, 1.0f / w, 1.0f / h);
					SetTaps(down.rows, 2, false);
					steps.push_back(std::move(down));
				}
				const std::int32_t least = a_f.stopAt2 && !a_f.adaptOff ? 2 : 1;
				// The levels start at the downsample's output.
				const auto [firstWidth, firstHeight] = OutputExtent(steps.back().key);
				std::int32_t width = static_cast<std::int32_t>(firstWidth), height = static_cast<std::int32_t>(firstHeight);
				std::uint32_t level = 0;
				const auto quarter = [](std::int32_t a_size) { return (a_size + 3) / 4; };
				while (least < width || least < height) {
					width = (std::max)(quarter(width), least);
					const auto next = quarter(height);
					height = (std::max)(next, least);
					const bool isLast = next <= least && width == least;
					if (isLast)
						a_state.lumParity = 1 - a_state.lumParity;
					if (!a_state.adapted || !isLast) {
						const auto effect = level == 0 ? E::ISHDRDownSample4RGB2Lum : E::ISHDRDownSample16Lum;
						const auto parity = static_cast<std::uint32_t>(a_state.lumParity);
						auto lum = hdrStep(effect, parity, level, isLast);
						const auto [w, h] = InputExtent(lum.key, 0);
						SetId(lum.rows, 0, 0.0f);
						SetId(lum.rows, 1, 1.0f / w, 1.0f / h);
						SetTaps(lum.rows, 2, level != 0);
						steps.push_back(std::move(lum));
					}
					++level;
				}
				if (a_state.adapted && level > 0) {
					auto adapt = hdrStep(E::ISHDRDownSample16LightAdapt, static_cast<std::uint32_t>(a_state.lumParity), level - 1, true);
					adapt.rows = adaptRows;
					const auto [w, h] = InputExtent(adapt.key, 0);
					SetId(adapt.rows, 3, 1.0f / w, 1.0f / h);
					SetId(adapt.rows, 0, 0.0f);
					SetTaps(adapt.rows, 4, true);
					steps.push_back(std::move(adapt));
				}
				a_state.adapted = level > 0;
				// The bloom: the blur effect of the radius index, its bright pass then its blur (ImageSpaceEffectBlur::UpdateParams). Post
				// Processing's bloom replaces it.
				if (!(globals::features::postProcessing.loaded && PostProcessing::SkipsVanillaBloom())) {
					const auto r = static_cast<std::uint32_t>(std::clamp(static_cast<std::int32_t>(a_f.base.hdr.bloomBlurRadius) - 1, 0, 6));
					const float threshold = a_f.bloomBoost + a_f.base.hdr.bloomThreshold;
					const auto radius = a_f.blurRadius[r];
					const float fraction = [&] {
						const float value = 1.0f - (static_cast<float>(radius) - static_cast<float>(r + 1));
						return value == 0.0f ? 1.0f : value;
					}();
					auto bright = hdrStep(kBrightPasses[r], static_cast<std::uint32_t>(a_state.lumParity));
					auto blur = hdrStep(kBloomBlurs[r], 0);
					// The bright pass writes the swap texture the blur reads. Both blur by its texel.
					const auto [w, h] = InputExtent(blur.key, 0);
					const auto vertical = BlurTaps(radius, fraction, true, 1.0f / h);
					const auto horizontal = BlurTaps(radius, fraction, false, 1.0f / w);
					const auto n = static_cast<std::uint32_t>((std::min)(radius, 7));
					// The HDR effect clears the blur effect's dynamic-viewport flag (+0x88) for its draw, so x is 1.
					const auto fill = [&](NativeSteps::Rows& a_rows, std::uint32_t a_first, const std::array<std::array<float, 4>, 15>& a_taps) {
						SetId(a_rows, a_first - 1, 1.0f, 0.0f, a_f.range, 1.0f / a_f.range);
						for (std::uint32_t tap = 0; tap < 2 * n + 1; ++tap) {
							const auto& t = a_taps[7 - n + tap];
							SetId(a_rows, a_first + tap, t[0], t[1], t[2], t[3]);
						}
					};
					if (a_f.blurBright[r]) {
						SetId(bright.rows, 0, threshold, a_f.base.hdr.bloomScale);
						fill(bright.rows, 2, vertical);
					} else {
						fill(bright.rows, 1, vertical);
					}
					steps.push_back(std::move(bright));
					fill(blur.rows, 1, horizontal);
					steps.push_back(std::move(blur));
				}
				tonemap.key = HdrStepOf(a_place, tonemapEffect, static_cast<std::uint32_t>(a_state.lumParity))->key;
				steps.push_back(std::move(tonemap));
				return steps;
			}

			/**
			* @brief ISTemporalAA's six rows (AE 107276) for an output of a_output's size. a_reset goes in the one value the engine always leaves
			* zero: CS's shader then writes the frame as it is and starts the history from it.
			*/
			NativeSteps::Rows TaaRows(const ImageSpaceFrame& a_f, const Extent& a_output, bool a_reset)
			{
				auto rows = ExplicitRows(6);
				const auto [w, h] = a_output;
				const float jx = a_f.jitter[0], jy = a_f.jitter[1];
				const float sx = std::ceil(jx) <= 0.5f ? 1.0f : -1.0f;
				const float sy = std::ceil(jy) <= 0.5f ? 1.0f : -1.0f;
				const auto tent = [](float a_v) { return a_v < -0.5f || a_v > 0.5f ? 0.0f : 1.0f - (std::abs(a_v) + std::abs(a_v)); };
				const float x0 = jx * 0.5f * w, y0 = jy * 0.5f * h;
				const float k = a_f.taaK;
				const float ta = tent(x0 * k * 0.5f), tb = tent(k * y0 * 0.5f), tc = tent(k * (y0 + sy) * 0.5f), td = tent((x0 + sx) * k * 0.5f);
				const float sum = tb * ta + tc * ta + tb * td + tc * td;
				SetId(rows, 0, 1.0f / w, 1.0f / h, w * (1.0f / w), h * (1.0f / h));
				SetId(rows, 1, jx * 0.5f, jy * 0.5f, 0.0f, a_reset ? 1.0f : 0.0f);
				SetId(rows, 2, tb * ta / sum, tc * ta / sum, tb * td / sum, tc * td / sum);
				SetId(rows, 3, sx * (1.0f / w), sy * (1.0f / h));
				SetId(rows, 4, a_f.taaBlend[0], a_f.taaBlend[1], a_f.taaBlend[2], a_f.taaBlend[3]);
				SetId(rows, 5, a_f.cameraNear, a_f.cameraFar, a_f.menu ? 1.0f : 0.0f, a_f.taaThreshold);
				return rows;
			}

			/**
			* @brief The end-of-frame routing, as RenderEndOfFrameEffects (AE 105674) picks its targets: the pre-tonemap slots, the HDR effect's
			* source and output and the post-tonemap (usesLDR) slots.
			*/
			struct EofRoute
			{
				std::vector<std::uint32_t> pre, ldr;  // the slots drawn before and after the tonemap, in order
				bool direct = false;
				std::int32_t hdrSource = 0, hdrOut = 0;
			};

			EofRoute RouteOf(const ImageSpaceFrame& a_f, std::int32_t a_source, std::int32_t a_final, std::int32_t a_spare)
			{
				EofRoute route;
				const auto active = [&](std::uint32_t a_slot) { return (a_f.slots >> a_slot & 1u) != 0; };
				std::int32_t source = a_source, spare = a_spare;
				for (std::uint32_t slot = 0; slot < Slot::kCount; ++slot) {
					if (!active(slot))
						continue;
					if (a_f.usesLdr && Slot::AfterTonemap(slot)) {
						route.ldr.push_back(slot);
						continue;
					}
					route.pre.push_back(slot);
					std::swap(source, spare);
				}
				route.direct = !a_f.taa && route.ldr.empty();
				route.hdrSource = source;
				route.hdrOut = route.direct ? a_final : RE::RENDER_TARGET::kIMAGESPACE_TEMP_COPY;
				return route;
			}

			/** @brief The end-of-frame steps after the HDR effect (or its copy): TAA and the screenshot copy. */
			std::vector<NativeStep> EofTailSteps(const ImageSpaceFrame& a_f, const EofRoute& route)
			{
				using E = Effects;
				std::vector<NativeStep> steps;
				if (!route.direct && a_f.taa) {
					const auto history = static_cast<std::uint16_t>(Frame::Driver::Current().parity & 1u);
					const auto normals = EngineNormalsParity();
					const auto effect = a_f.taaWater ? E::ISTemporalAA_Water : E::ISTemporalAA;
					NativeStep taa{ .key = { WorldScope::Taa, effect, Variant::Taa(history, normals) }, .group = ChainGroup::kTaa, .effect = EffectIndex(effect) };
					const auto output = OutputExtent(taa.key);
					taa.reset = R().taaHistory.Next({ static_cast<std::uint32_t>(output.first), static_cast<std::uint32_t>(output.second) }, globals::state->HistoryBreaks());
					taa.rows = TaaRows(a_f, output, taa.reset != nullptr);
					steps.push_back(std::move(taa));
				} else
					R().taaHistory.Stale();
				// The copy reads the final target, before the post-tonemap slots draw into it.
				if (a_f.screenshot)
					steps.push_back(Step(WorldScope::Screenshot, E::ISCopy, 0, ChainGroup::kScreenshot));
				return steps;
			}

			/**
			* @brief Before AE 1.7.99 the engine leaves the shaders' selector float unset, so the steps set it in their rows, from the parent
			* effect's +0x88.
			*/
			void SetLegacySelector(NativeStep& a_step, bool a_dynamic)
			{
				if (!LegacyGraphicsCompatibility::IsLegacyVersion())
					return;
				const auto translation = LegacyGraphicsCompatibility::GetLegacyImageSpaceSelectorTranslation(a_step.key.effect);
				if (!translation)
					return;
				// The float index is compared with the size in rows, so the radial blur's (index 7, two rows) is never set.
				if (translation->floatIndex >= a_step.rows.count)
					return;
				const auto id = static_cast<std::uint32_t>(translation->floatIndex / 4);
				const float value = LegacyGraphicsCompatibility::ResolveLegacyImageSpaceSelector(*translation, a_dynamic);
				std::memcpy(a_step.rows.bytes.data() + (a_step.rows.offsets[id] + translation->floatIndex % 4) * 4u, &value, 4);
			}

			/** @brief One slot step: the slot's group and scope, variant 0, the effect's param rows all zero. */
			NativeStep SlotStep(std::uint32_t a_slot, bool a_ldr, Effects::ImageSpaceEffectEnum a_effect)
			{
				return Step(a_ldr ? WorldScope::LdrSlot : WorldScope::PreSlot, a_effect, 0, SlotGroup(a_slot, a_ldr));
			}

			/** @brief Refraction (ImageSpaceEffectRefraction::UpdateParams, AE 107745): one row, the manager's refraction tint. */
			std::vector<NativeStep> RefractionSteps(const ImageSpaceFrame& a_f)
			{
				std::vector<NativeStep> steps;
				auto step = SlotStep(Slot::kRefraction, false, Effects::ISRefraction);
				const auto& tint = a_f.refractionTint;
				SetId(step.rows, 0, tint[0], tint[1], tint[2], tint[3]);
				// Without the world map's slot before it, the scene is still what the world left in kMAIN.
				if (!(a_f.slots >> Slot::kWorldMap & 1u))
					step.key.variant = Variant::kRefractionDirect;
				steps.push_back(std::move(step));
				return steps;
			}

			/**
			* @brief FXAA (bFXAAEnabled:Display). The engine's effect fills its four rows once, at construction, from the display size.
			* Its pixel shader reads the first: one texel of the image.
			*/
			std::vector<NativeStep> FxaaSteps()
			{
				std::vector<NativeStep> steps;
				auto step = SlotStep(Slot::kFxaa, false, Effects::ISFXAA);
				const auto [w, h] = InputExtent(step.key, 0);
				SetId(step.rows, 0, 1.0f / w, 1.0f / h);
				SetLegacySelector(step, false);
				steps.push_back(std::move(step));
				return steps;
			}

			/** @brief The radial blur (ImageSpaceEffectRadialBlur::UpdateParams, AE 107752): two rows of the ImageSpace data, copied. */
			std::vector<NativeStep> RadialSteps(const ImageSpaceFrame& a_f, bool a_ldr)
			{
				std::vector<NativeStep> steps;
				auto step = SlotStep(Slot::kRadialBlur, a_ldr, kEffects[static_cast<std::size_t>(a_f.radialEffect)].id);
				SetId(step.rows, 0, a_f.Mod(RE::ImageSpaceModData::kRadialBlurStrength), a_f.Mod(RE::ImageSpaceModData::kRadialBlurRampup), a_f.Mod(RE::ImageSpaceModData::kRadialBlurStart), a_f.Mod(RE::ImageSpaceModData::kRadialBlurRampdown));
				SetId(step.rows, 1, a_f.Mod(RE::ImageSpaceModData::kRadialBlurCenterX), a_f.Mod(RE::ImageSpaceModData::kRadialBlurCenterY), a_f.Mod(RE::ImageSpaceModData::kRadialBlurDownStart), 0.0f);
				SetLegacySelector(step, a_f.radialDynamic);
				steps.push_back(std::move(step));
				return steps;
			}

			/** @brief A compute blur pass of the depth of field. */
			NativeStep DofBlurStep(bool a_ldr, bool a_vertical)
			{
				using E = Effects;
				const auto effect = a_vertical ? E::ISDepthOfFieldBlurVCS : E::ISDepthOfFieldBlurHCS;
				NativeStep step{ .key = { a_ldr ? WorldScope::LdrSlot : WorldScope::PreSlot, effect, 0 }, .group = SlotGroup(Slot::kDepthOfField, a_ldr), .effect = EffectIndex(effect) };
				SetBlurCs(step, a_vertical, a_vertical ? kDofGridY : kDofGridX);
				return step;
			}

			/** @brief Whether the underwater data overrides the depth of field's param (mode 1). */
			bool DofOverride(const ImageSpaceFrame& a_f)
			{
				return a_f.underwater == 1 && a_f.underwaterData;
			}

			/**
			* @brief The depth of field (ImageSpaceEffectDepthOfField::Render and UpdateParams, AE 107385 and 107388; the underwater form
			* AE 107391): the downsample, the compute blur and the composites its step flags turn on. SlotGap says which flags it draws.
			*/
			std::vector<NativeStep> DofSteps(const ImageSpaceFrame& a_f, bool a_ldr)
			{
				using E = Effects;
				std::vector<NativeStep> steps;
				const auto& flags = a_f.dofSteps;
				const auto bitsOf = [](float a_mode) { return static_cast<std::uint64_t>(static_cast<std::int64_t>(a_mode)); };
				// The ImageSpace data's DoF, or the underwater data's when the player is under water (mode 2).
				const bool fromUnderwater = a_f.underwater == 2 && a_f.underwaterData;
				float strength = fromUnderwater ? a_f.underwaterDof[0] : a_f.Mod(RE::ImageSpaceModData::kDOFStrength);
				float distance = fromUnderwater ? a_f.underwaterDof[1] : a_f.Mod(RE::ImageSpaceModData::kDOFDistance);
				float range = fromUnderwater ? a_f.underwaterDof[2] : a_f.Mod(RE::ImageSpaceModData::kDOFRange);
				const auto bits = bitsOf(fromUnderwater ? a_f.underwaterDof[3] : a_f.Mod(RE::ImageSpaceModData::kDOFMode));
				const auto form = static_cast<std::uint32_t>(bits & 3u);
				const float notDistant = form > 1 ? 0.0f : 1.0f;
				const float noBlurFar = (bits & 1u) ? 0.0f : 1.0f;
				float sky = (bits & 4u) ? 1.0f : 0.0f;
				float scale = kDofNoRange, offset = kDofNoRange;
				if ((bits & 0x80u) && a_f.underwater != 1) {
					// The custom range from the INI (415136 to 415142).
					const auto& c = a_f.dofCustom;
					scale = 1.0f / ((c[1] - c[0]) + kDofEpsilon);
					offset = c[0] * scale;
					strength = c[6] * c[4];
					sky = c[5] * c[6];
					distance = c[3];
					range = c[2];
				}
				// UpdateParams points list entry 2 at the form of the mode.
				const bool override = DofOverride(a_f);
				E::ImageSpaceEffectEnum entry2 = flags[3] ? (form == 2 ? E::ISDistantBlurFogged : E::ISDepthOfFieldFogged) :
				                                 flags[4] ? (form == 2 ? E::ISDistantBlurMaskedFogged : E::ISDepthOfFieldMaskedFogged) :
				                                            (form == 2 ? E::ISDistantBlur : E::ISDepthOfField);
				const auto underwaterBits = bitsOf(a_f.underwaterDof[3]);
				if (override)
					entry2 = (underwaterBits & 3u) == 2 ? E::ISDistantBlurMaskedFogged : E::ISDepthOfFieldMaskedFogged;
				const std::array<E::ImageSpaceEffectEnum, 3> composites{ entry2, E::ISDepthOfFieldFogged, E::ISDepthOfFieldMaskedFogged };
				const auto& fog = a_f.underwaterFog;
				if (flags[0]) {
					// The downsample's rows (the end of UpdateParams, skipped in the underwater override): the source's texel size and the
					// four taps of its Setup (AE 391299).
					auto down = SlotStep(Slot::kDepthOfField, a_ldr, E::ISHDRDownSample4);
					const auto [w, h] = InputExtent(down.key, 0);
					SetId(down.rows, 0, 1.0f);
					SetId(down.rows, 1, 1.0f / w, 1.0f / h);
					SetTaps(down.rows, 2, false);
					steps.push_back(std::move(down));
				}
				if (flags[1]) {
					steps.push_back(DofBlurStep(a_ldr, false));
					steps.push_back(DofBlurStep(a_ldr, true));
				}
				for (std::uint32_t k = 2; k < 5; ++k) {
					if (!flags[k])
						continue;
					auto step = SlotStep(Slot::kDepthOfField, a_ldr, composites[k - 2]);
					const auto [w, h] = OutputExtent(step.key);
					SetId(step.rows, 0, 1.0f / w, 1.0f / h);
					SetId(step.rows, 1, range, distance, a_f.cameraNear, a_f.cameraFar);
					SetId(step.rows, 2, strength, notDistant, noBlurFar, sky);
					SetId(step.rows, 3, a_f.dofNear, a_f.dofFar, scale, offset);
					if (override) {
						const auto& u = a_f.underwaterDof;
						SetId(step.rows, 4, fog[0], fog[1], fog[2], fog[3]);
						SetId(step.rows, 5, fog[4], fog[5], fog[6], 0.0f);
						SetId(step.rows, 6, u[2], u[1], a_f.cameraNear, a_f.cameraFar);
						SetId(step.rows, 7, u[0], (underwaterBits & 3u) > 1 ? 0.0f : 1.0f, (underwaterBits & 1u) ? 0.0f : 1.0f, (underwaterBits & 4u) ? 1.0f : 0.0f);
					} else if (flags[3]) {
						SetId(step.rows, 4, fog[0], fog[1], fog[2], fog[3]);
						SetId(step.rows, 5, fog[4], fog[5], fog[6], 0.0f);
					}
					SetLegacySelector(step, a_f.dofDynamic);
					steps.push_back(std::move(step));
				}
				return steps;
			}

			/**
			* @brief One draw of effects 9 to 15, the blurs the full-screen blur and get hit draw (ImageSpaceEffectBlur::UpdateParams, AE 108558):
			* radius index a_r, its weights interpolated by the radius its parent handed over (AE 415421), the texel size of its
			* source. Its first draw takes the vertical taps, its second the horizontal ones. Row 0's x is 0 with the blur's flag (+0x88).
			*/
			NativeStep SlotBlurStep(const ImageSpaceFrame& a_f, std::uint32_t a_slot, bool a_ldr, std::uint32_t a_r, float a_handoff, bool a_dynamic,
				bool a_vertical, std::uint32_t a_occurrence)
			{
				const auto effect = SlotBlurOf(a_r);
				auto step = Step(a_ldr ? WorldScope::LdrSlot : WorldScope::PreSlot, effect, Variant::Inner(a_slot, a_occurrence, false),
					SlotGroup(a_slot, a_ldr));
				const auto radius = a_f.slotBlurRadius[a_r];
				const float fraction = [&] {
					const float value = 1.0f - (static_cast<float>(radius) - a_handoff);
					return value == 0.0f ? 1.0f : value;
				}();
				const auto [w, h] = InputExtent(step.key, 0);
				const auto taps = BlurTaps(radius, fraction, a_vertical, a_vertical ? 1.0f / h : 1.0f / w);
				const auto n = static_cast<std::uint32_t>(std::clamp(radius, 0, 7));
				SetId(step.rows, 0, a_dynamic ? 0.0f : 1.0f, 0.0f, a_f.range, 1.0f / a_f.range);
				for (std::uint32_t tap = 0; tap < 2 * n + 1; ++tap) {
					const auto& t = taps[7 - n + tap];
					SetId(step.rows, 1 + tap, t[0], t[1], t[2], t[3]);
				}
				return step;
			}

			/** @brief The full-screen blur's radius from manager +0x128: rounded up (down below zero), at least 2 while the camera moved. */
			std::int32_t FullBlurDrawnRadius(const ImageSpaceFrame& a_f)
			{
				const float amount = a_f.Mod(RE::ImageSpaceModData::kBlurRadius);
				auto radius = static_cast<std::int32_t>(amount);
				if (radius != INT32_MIN && static_cast<float>(radius) != amount && !std::signbit(amount))
					++radius;
				if (a_f.fullBlurAtLeast2 && radius < 2)
					radius = 2;
				return radius;
			}

			/**
			* @brief The full-screen blur (ImageSpaceEffectFullScreenBlur::Render and UpdateParams, AE 108563 and 108564): the downsample into
			* rt22, the blur of its radius between rt22 and rt26, and the upsample back, which blends over the image below an amount of 1.
			* CS draws it in place, so the engine's copy of the input before the blend has no step. With fullBlurLegacy the blurs take the
			* effect's flag and the upsample's row 0 x is 1.
			*/
			std::vector<NativeStep> FullBlurSteps(const ImageSpaceFrame& a_f, bool a_ldr)
			{
				using E = Effects;
				std::vector<NativeStep> steps;
				const auto scope = a_ldr ? WorldScope::LdrSlot : WorldScope::PreSlot;
				const auto group = SlotGroup(Slot::kFullScreenBlur, a_ldr);
				const float amount = a_f.Mod(RE::ImageSpaceModData::kBlurRadius);
				{
					auto down = Step(scope, E::ISHDRDownSample4, Variant::Inner(Slot::kFullScreenBlur, 0, false), group);
					const auto [w, h] = InputExtent(down.key, 0);
					SetId(down.rows, 0, 0.0f);
					SetId(down.rows, 1, 1.0f / w, 1.0f / h);
					SetTaps(down.rows, 2, false);
					steps.push_back(std::move(down));
				}
				if (const auto radius = FullBlurDrawnRadius(a_f); radius >= 1 && radius <= 7) {
					const auto r = static_cast<std::uint32_t>(radius - 1);
					const bool dynamic = a_f.fullBlurLegacy ? a_f.fullBlurDynamic : a_f.slotBlurDynamic[r];
					steps.push_back(SlotBlurStep(a_f, Slot::kFullScreenBlur, a_ldr, r, amount, dynamic, true, 0));
					steps.push_back(SlotBlurStep(a_f, Slot::kFullScreenBlur, a_ldr, r, amount, dynamic, false, 1));
				}
				{
					const bool blended = amount < 1.0f;
					auto up = Step(scope, E::ISHDRDownSample4, Variant::Inner(Slot::kFullScreenBlur, 1, blended), group);
					const auto [w, h] = OutputExtent(up.key);
					SetId(up.rows, 0, a_f.fullBlurLegacy ? 1.0f : 0.0f);
					SetId(up.rows, 1, 1.0f / w, 1.0f / h, (std::min)(amount, 1.0f), 0.0f);
					SetTaps(up.rows, 2, false);
					steps.push_back(std::move(up));
				}
				return steps;
			}

			/**
			* @brief Get hit (ImageSpaceEffectGetHit::UpdateParams, AE 108553, drawn by the base Render): the copy into the get-hit buffer, the
			* radius-index-1 blur twice (radius 2's weights), and the double vision over the image. Its rows turn with the timer.
			*/
			std::vector<NativeStep> GetHitSteps(const ImageSpaceFrame& a_f, bool a_ldr)
			{
				using E = Effects;
				std::vector<NativeStep> steps;
				const auto scope = a_ldr ? WorldScope::LdrSlot : WorldScope::PreSlot;
				const auto group = SlotGroup(Slot::kGetHit, a_ldr);
				steps.push_back(Step(scope, E::ISCopy, Variant::Inner(Slot::kGetHit, 0, false), group));
				for (std::uint32_t k = 0; k < 4; ++k)
					steps.push_back(SlotBlurStep(a_f, Slot::kGetHit, a_ldr, 1, kGetHitRadius, a_f.getHitDynamic, k % 2 == 0, k));
				auto vision = Step(scope, E::ISDoubleVision, Variant::Inner(Slot::kGetHit, 0, false), group);
				const float strength = a_f.Mod(RE::ImageSpaceModData::kDoubleVisionStrength);
				const float angle = a_f.timer * kGetHitTurn;
				SetId(vision.rows, 0, 0.0f, 0.0f, a_f.getHitScale * a_f.getHitAmount, a_f.getHitAmount);
				SetId(vision.rows, 1, std::sin(angle) * strength, std::cos(angle) * strength, 1.0f, 1.0f);
				SetLegacySelector(vision, a_f.getHitDynamic);
				steps.push_back(std::move(vision));
				return steps;
			}

			/**
			* @brief The world map (ImageSpaceEffectWorldMap::UpdateParams, AE 107802): the far blur from the camera's near and far, the blur row
			* MapMenu writes, and half a texel of the destination.
			*/
			std::vector<NativeStep> WorldMapSteps(const ImageSpaceFrame& a_f)
			{
				std::vector<NativeStep> steps;
				auto step = SlotStep(Slot::kWorldMap, false, kEffects[static_cast<std::size_t>(a_f.worldMapEffect)].id);
				SetId(step.rows, 0, kDofNoRange, a_f.cameraNear, a_f.cameraFar - a_f.cameraNear, a_f.cameraFar * a_f.cameraNear);
				const auto& dof = a_f.worldMapDof;
				SetId(step.rows, 1, dof[0], dof[1], dof[2], dof[3]);
				const auto [w, h] = OutputExtent(step.key);
				SetId(step.rows, 2, kWorldMapTexel / w, kWorldMapTexel / h);
				SetLegacySelector(step, a_f.worldMapDynamic);
				steps.push_back(std::move(step));
				return steps;
			}

			/** @brief Why CS has no steps for an active slot this frame, or null. */
			const char* SlotGap(const ImageSpaceFrame& a_f, std::uint32_t a_slot)
			{
				const auto& flags = a_f.dofSteps;
				switch (a_slot) {
				case Slot::kWorldMap:
					return a_f.worldMapEffect < 0 ? "the world map's shader is not one CS covers" : nullptr;
				case Slot::kDepthOfField:
					if (flags[1] && !a_f.dofCompute)
						return "the depth of field's blur is set to its pixel shaders, and only the compute blur has steps";
					{
						// UpdateParams writes one composite's param, picked by the flags. Another one's holds an earlier frame's values.
						const std::uint32_t written = flags[3] ? 3u : flags[4] ? 4u :
						                                                         2u;
						for (std::uint32_t k = 2; k < 5; ++k)
							if (flags[k] && (k != written || (DofOverride(a_f) && k != 4)))
								return "the depth of field draws a composite whose parameters this frame did not set";
					}
					return nullptr;
				case Slot::kUnused:
					return "the slot has no effect";
				case Slot::kRadialBlur:
					return a_f.radialEffect < 0 ? "the radial blur's shader is not one CS covers" : nullptr;
				default:
					return nullptr;
				}
			}

			/** @brief A slot's steps. SlotGap has said CS has them. */
			std::vector<NativeStep> SlotSteps(const ImageSpaceFrame& a_f, std::uint32_t a_slot, bool a_ldr)
			{
				switch (a_slot) {
				case Slot::kWorldMap:
					return WorldMapSteps(a_f);
				case Slot::kRefraction:
					return RefractionSteps(a_f);
				case Slot::kFxaa:
					return FxaaSteps();
				case Slot::kDepthOfField:
					return DofSteps(a_f, a_ldr);
				case Slot::kRadialBlur:
					return RadialSteps(a_f, a_ldr);
				case Slot::kFullScreenBlur:
					return FullBlurSteps(a_f, a_ldr);
				case Slot::kGetHit:
					return GetHitSteps(a_f, a_ldr);
				default:
					return {};
				}
			}

			/** @brief Whether a step is one of the RenderWorld scopes' (WorldSteps.cpp), not the post chain's. */
			bool WorldStepKey(const StepKey& a_key)
			{
				switch (a_key.scope) {
				case WorldScope::Reflections:
				case WorldScope::Ssao:
				case WorldScope::Snow:
				case WorldScope::SsaoComposite:
				case WorldScope::WaterBlend:
					return true;
				default:
					return false;
				}
			}

			/** @brief The levels of the build the frame holds for the HDR part, which the luminance keys count. 0 with none held. */
			std::uint32_t HeldLevels()
			{
				const auto held = Chain().group.Held(1);
				return held ? held->levels : 0u;
			}

			/**
			* @brief Makes a_data a menu scene's ImageSpace data: a_override as ImageSpaceManager's copy (AE 105687: clear
			* AE 107113, copy AE 107114, clear) and finish (AE 105690, AE 107115) make it, in their float operations. The radial blur's
			* values keep what a_data held (the HDR effect reads none of them).
			*/
			void MenuData(const MenuOverride& a_override, GameInputs& a_data)
			{
				static_assert(sizeof(MenuOverride) == sizeof(a_data.base));
				std::memcpy(static_cast<void*>(&a_data.base), a_override.data(), sizeof(a_data.base));
				// The copy multiplies the tint's colour by its amount, and the finish divides it again while the amount is positive.
				auto& [amount, colour] = a_data.base.tint;
				colour.red *= amount;
				colour.green *= amount;
				colour.blue *= amount;
				if (0.0f < amount) {
					const float inverse = 1.0f / amount;
					colour.red *= inverse;
					colour.green *= inverse;
					colour.blue *= inverse;
				}
				// The fade, the blur radius, the double vision and the radial blur's strength are cleared. The modifiers' depth of field is the base's.
				std::fill_n(a_data.mod.begin(), RE::ImageSpaceModData::kRadialBlurStrength + 1, 0.0f);
				static_assert(sizeof(a_data.base.depthOfField) == (RE::ImageSpaceModData::kDOFMode - RE::ImageSpaceModData::kDOFStrength + 1) * sizeof(float));
				std::memcpy(&a_data.mod[RE::ImageSpaceModData::kDOFStrength], &a_data.base.depthOfField, sizeof(a_data.base.depthOfField));
			}

			/** @brief A menu scene's HDR steps from a_source into a_final: the world HDR effect's, from a_data with the adaptation reset (AE 107184). */
			std::vector<NativeStep> MenuHdrSteps(const ImageSpaceFrame& a_frame, PostState& a_state, std::int32_t a_source, std::int32_t a_final, std::uint32_t a_levels)
			{
				a_state.adapted = false;
				a_state.resetPending = false;
				// The menu render swaps the framebuffer range for 1 around its draws (AE 52727: 414582 and 414583 from constants), which
				// the bloom blur's rows read.
				auto frame = a_frame;
				frame.range = 1.0f;
				return HdrSteps({ .menu = true, .source = a_source, .final = a_final }, frame, a_state, a_levels);
			}

			/** @brief The manager's spare image-space target (+0x60), which the slots ping-pong with. */
			std::int32_t SpareTarget()
			{
				return Field<std::int32_t>(ManagerBase(), 0x60);
			}

			/** @brief Sets the shadow state's alpha blend mode to 0, as the engine's effects leave it after a blended draw. */
			void ResetAlphaBlend()
			{
				auto& shadow = RE::BSGraphics::RendererShadowState::GetSingleton()->GetRuntimeData();
				if (shadow.alphaBlendMode != 0) {
					shadow.alphaBlendMode = 0;
					shadow.stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_BLEND);
				}
			}

			/**
			* @brief One end-of-frame slot: its steps staged natively, then the state its Render leaves for the slots and
			* frames after it.
			*/
			void RunSlot(std::uint32_t a_slot, bool a_ldr)
			{
				auto& r = R();
				ZoneScopedN("CS.PostNative.SlotEffect");
				const auto steps = SlotSteps(r.frame, a_slot, a_ldr);
				for (const auto& step : steps)
					Stage(step);
				// The full-screen blur sets alpha blend mode 1 around its blended upsample and leaves mode 0.
				if (a_slot == Slot::kFullScreenBlur && r.frame.Mod(RE::ImageSpaceModData::kBlurRadius) < 1.0f)
					ResetAlphaBlend();
				// Get hit's base Render gives its blur (effect 10) its own flag, which stays for the full-screen blur's next draw of it.
				if (a_slot == Slot::kGetHit)
					r.hitBlurDynamic = r.frame.getHitDynamic;
				if (a_slot == Slot::kRefraction)
					Frame::PostChain::ClearRefractionDrawn();
			}
		}
	}

	namespace NativePost
	{
		Globals& G()
		{
			static Globals globals;
			return globals;
		}

		void ResolveGlobals()
		{
			auto& g = G();
			g.filmic = At<bool>(513490, 391339);
			g.reinhardWhite = At<float>(513492, 391342);
			g.filmicWhite = At<float>(513494, 391345);
			g.saturationBoost = At<float>(513472, 391312);
			g.brightnessBoost = At<float>(513467, 391305);
			g.brightnessBoostMap = At<float>(513480, 391324);
			g.contrastBoost = At<float>(513470, 391309);
			g.contrastBoostMap = At<float>(513478, 391321);
			g.adaptSpeed = At<float>(513484, 391330);
			g.adaptStrength = At<float>(513486, 391333);
			g.menuTimer = At<float>(513482, 391327);
			g.bloomBoost = At<float>(513474, 391315);
			g.bloomBoostMap = At<float>(513476, 391318);
			g.stopAt2 = At<bool>(513488, 391336);
			g.worldMap = At<bool>(528107, 415052);
			g.adaptOff = At<bool>(528106, 415051);
			g.adaptReset = At<bool>(528108, 415053);
			g.frameTime = At<float>(513214, 390954);
			g.range = At<float>(513233, 390973);
			g.taaReset = At<bool>(513663, 391591);
			g.taaK = At<float>(513664, 391592);
			g.taaBlend = At<float>(513665, 391593);
			g.taaThreshold = At<float>(513677, 391611);
			g.adapted = At<RE::ImageSpaceTexture>(513464, 391302);
			g.blurWeights = At<std::byte>(513468, 391307, -0xE8);
			g.eof = At<bool>(513299, 391055);
			g.hdr = At<bool>(513463, 391301);
			g.frameCounter = At<std::uint32_t>(525008, 411489);
			g.underwater = At<std::int32_t>(513267, 391008);
			for (std::uint64_t i = 0; i < 7; ++i) {
				g.underwaterFog[i] = At<float>(528176 + i, 415121 + i);
				g.dofCustom[i] = At<float>(528191 + i, 415136 + i);
			}
			g.dofCompute = At<bool>(513727, 391684);
			g.blurCameraGate = At<bool>(527646, 414598);
			g.getHitScale = At<float>(528473, 415419);
			g.getHitAmount = At<float>(528474, 415420);
			g.timer = At<float>(513213, 390953);
			g.worldMapDof = At<float>(528355, 415301);
			g.ready = true;
		}

		Runtime& R()
		{
			static Runtime runtime;
			return runtime;
		}

		std::uintptr_t ManagerBase()
		{
			return reinterpret_cast<std::uintptr_t>(RE::ImageSpaceManager::GetSingleton());
		}

		void ReadGameA(GameInputs& a_in)
		{
			const auto& g = G();
			const auto base = reinterpret_cast<std::uintptr_t>(CS_ENGINE_READ(ImageSpace, CapturePoint, RE::ImageSpaceManager::GetSingleton()));
			if (!g.ready || !base)
				return;
			const auto* data = reinterpret_cast<const RE::ImageSpaceData*>(base + kData);
			static_cast<RE::ImageSpaceBaseData&>(a_in.base) = data->baseData;
			std::memcpy(a_in.mod.data(), data->modData.data, sizeof(a_in.mod));
			a_in.filmic = *g.filmic;
			a_in.worldMap = *g.worldMap;
			a_in.adaptOff = *g.adaptOff;
			a_in.stopAt2 = *g.stopAt2;
			auto* ui = CS_ENGINE_READ(UI, CapturePoint, RE::UI::GetSingleton());
			a_in.menu = ui && ui->numPausesGame != 0;
			a_in.reinhardWhite = *g.reinhardWhite;
			a_in.filmicWhite = *g.filmicWhite;
			a_in.saturationBoost = *g.saturationBoost;
			a_in.brightnessBoost = a_in.worldMap ? *g.brightnessBoostMap : *g.brightnessBoost;
			a_in.contrastBoost = a_in.worldMap ? *g.contrastBoostMap : *g.contrastBoost;
			a_in.adaptSpeed = *g.adaptSpeed;
			a_in.adaptStrength = *g.adaptStrength;
			a_in.bloomBoost = a_in.worldMap ? *g.bloomBoostMap : *g.bloomBoost;
			a_in.frameTime = *g.frameTime;
			a_in.menuTimer = *g.menuTimer;
			a_in.range = *g.range;
			for (std::uint32_t r7 = 0; r7 < 7; ++r7) {
				const auto blur = EffectAt(Slot::kFirstBloomBlur + r7);
				a_in.blurRadius[r7] = blur ? Field<std::int32_t>(blur, 0x90) : 0;
				a_in.blurBright[r7] = blur && Field<bool>(blur, 0x94);
			}
			a_in.hdr = *g.hdr;
			a_in.eof = *g.eof;
			a_in.usesLdr = Field<bool>(base, 0x210);
			if (const auto sil = Field<std::uintptr_t>(base, 0x1d8))
				a_in.sil = Field<bool>(sil, 0x10);
			if (const auto iblf = Field<std::uintptr_t>(base, 0x180))
				a_in.iblf = Field<bool>(iblf, 0x30);
			if (const auto taa = Field<std::uintptr_t>(base, 0x1f0))
				a_in.taaWater = Field<bool>(taa, 0x38);
			a_in.taaK = *g.taaK;
			std::memcpy(a_in.taaBlend.data(), g.taaBlend, sizeof(a_in.taaBlend));
			a_in.taaThreshold = *g.taaThreshold;
			a_in.read = true;
		}

		void ReadGameB(GameInputs& a_in)
		{
			const auto& g = G();
			const auto base = reinterpret_cast<std::uintptr_t>(CS_ENGINE_READ(ImageSpace, CapturePoint, RE::ImageSpaceManager::GetSingleton()));
			if (!g.ready || !base)
				return;
			// The slots' IsActive read only game state (the ImageSpace data, the effects' enabled flags, the underwater state), except
			// refraction's, which reads the flags its geometry sets while the frame draws (ReadB).
			a_in.gameSlots = 0;
			if (a_in.eof)
				for (std::uint32_t slot = 0; slot < Slot::kCount; ++slot) {
					auto* effect = reinterpret_cast<RE::ImageSpaceEffect*>(EffectAt(slot));
					if (slot != Slot::kRefraction && effect && effect->IsActive())
						a_in.gameSlots |= static_cast<std::uint8_t>(1u << slot);
				}
			a_in.screenshot = Field<bool>(base, 0x211);
			a_in.frameCounter = *g.frameCounter;
			std::memcpy(a_in.refractionTint.data(), reinterpret_cast<const void*>(base + 0x98), sizeof(a_in.refractionTint));
			a_in.dofCompute = *g.dofCompute;
			// With the slots above, so the steps drawn are of the update that turned the slot on.
			a_in.dofSteps = {};
			if (const auto dof = EffectAt(Slot::kDepthOfField))
				if (const auto* steps = Field<const bool*>(dof, 0x98))
					std::memcpy(a_in.dofSteps.data(), steps, sizeof(a_in.dofSteps));
			a_in.underwater = *g.underwater;
			const auto underwater = Field<std::uintptr_t>(base, 0xb8);
			a_in.underwaterData = underwater != 0;
			a_in.underwaterDof = {};
			if (underwater)
				std::memcpy(a_in.underwaterDof.data(), reinterpret_cast<const void*>(underwater + 0x40), sizeof(a_in.underwaterDof));
			for (std::size_t i = 0; i < 7; ++i) {
				a_in.underwaterFog[i] = *g.underwaterFog[i];
				a_in.dofCustom[i] = *g.dofCustom[i];
			}
			a_in.dofDynamic = EffectAt(Slot::kDepthOfField) && Field<bool>(EffectAt(Slot::kDepthOfField), 0x88);
			a_in.radialDynamic = EffectAt(Slot::kRadialBlur) && Field<bool>(EffectAt(Slot::kRadialBlur), 0x88);
			// Not EffectOf: this is the game thread, and the render thread fills its table.
			const auto effectAmong = [](std::initializer_list<Effects::ImageSpaceEffectEnum> a_effects, const RE::ImageSpaceEffect* a_drawn) {
				for (const auto effect : a_effects)
					if (ManagerShader(effect) == a_drawn)
						return EffectIndexOf(effect);
				return -1;
			};
			// The radial blur draws the one shader its Setup picked by quality (AE 107750): its list's first entry.
			a_in.radialEffect = -1;
			if (const auto radial = EffectAt(Slot::kRadialBlur))
				if (const auto* list = Field<RE::ImageSpaceEffect* const*>(radial, 0x18); list && list[0])
					a_in.radialEffect = effectAmong({ Effects::ISRadialBlur, Effects::ISRadialBlurMedium, Effects::ISRadialBlurHigh }, list[0]);
			// The world map draws the one shader its Setup picked (AE 107801: with or without the sky blur).
			a_in.worldMapEffect = -1;
			if (const auto map = EffectAt(Slot::kWorldMap)) {
				if (const auto* list = Field<RE::ImageSpaceEffect* const*>(map, 0x18); list && list[0])
					a_in.worldMapEffect = effectAmong({ Effects::ISWorldMap, Effects::ISWorldMapNoSkyBlur }, list[0]);
				a_in.worldMapDynamic = Field<bool>(map, 0x88);
			}
			std::memcpy(a_in.worldMapDof.data(), g.worldMapDof, sizeof(a_in.worldMapDof));
			// The full-screen blur and get hit. Their blurs hold a radius (+0x90) and flag (+0x88).
			for (std::uint32_t r = 0; r < 7; ++r)
				if (const auto blur = EffectAt(Slot::kFirstBlur + r)) {
					a_in.slotBlurRadius[r] = Field<std::int32_t>(blur, 0x90);
					a_in.slotBlurDynamic[r] = Field<bool>(blur, 0x88);
				}
			if (const auto full = EffectAt(Slot::kFullScreenBlur)) {
				a_in.fullBlurDynamic = Field<bool>(full, 0x88);
				// Legacy Graphics Compatibility's full-screen blur adapter adds an eleventh entry (its HasElevenSlots and the copy there).
				const auto& object = *reinterpret_cast<const RE::ImageSpaceEffect*>(full);
				a_in.fullBlurLegacy = object.effects.size() >= 11 && object.effectParams.size() >= 11 && object.effectTextures.size() >= 11 && object.effects[10];
			}
			a_in.getHitDynamic = EffectAt(Slot::kGetHit) && Field<bool>(EffectAt(Slot::kGetHit), 0x88);
			a_in.getHitScale = *g.getHitScale;
			a_in.getHitAmount = *g.getHitAmount;
			a_in.timer = *g.timer;
		}

		const Block* NativeBlock()
		{
			return Snapshot::CurrentBlock<Block>();
		}

		void ReadA()
		{
			ZoneScopedN("CS.PostNative.ReadA");
			auto& r = R();
			auto& f = r.frame;
			f = {};
			const auto& g = G();
			const auto base = ManagerBase();
			if (!g.ready || !base)
				return;
			const auto* block = NativeBlock();
			if (!block)
				return;
			static_cast<GameInputs&>(f) = block->inputs;
			if (!f.read)
				return;
			if (r.hitBlurDynamic)
				f.slotBlurDynamic[1] = *r.hitBlurDynamic;
			// The engine can make these late, and their passes need a build with them: EffectOf raises the shape at the first sight.
			for (const auto effect : { f.radialEffect, f.worldMapEffect })
				if (effect >= 0)
					(void)EffectOf(ShaderOf(static_cast<std::size_t>(effect)));
			// The resets come from the snapshot's count (RunHdr), not the engine's flag.
			r.state.resetPending = false;
			f.screenshot = SaveScreenshotDue();
		}

		void ReadB()
		{
			ZoneScopedN("CS.PostNative.ReadB");
			auto& f = R().frame;
			const auto base = ManagerBase();
			f.readB = false;
			if (!f.read || !base)
				return;
			const auto* block = NativeBlock();
			if (!block)
				return;
			f.slots = f.gameSlots;
			if (globals::features::postProcessing.SkipsVanillaDoF())
				f.slots &= static_cast<std::uint8_t>(~Frame::PostChain::kDepthOfFieldSlot);
			if (f.eof && Frame::PostChain::RefractionDrawn())
				f.slots |= 1u << Slot::kRefraction;
			// CS's VL render, from the snapshot.
			f.volumetric = VolumetricLightingPasses::NativeActive();
			f.vlColour = VolumetricLightingPasses::NativeColour();
			const auto& frustum = MainCamera().frustum;
			f.cameraNear = frustum.fNear;
			f.cameraFar = frustum.fFar;
			f.jitter = Snapshot::FrameCamera::Jitter();
			// The driver took the camera's near and far in its game half.
			if (const auto& prepared = Native::Scene::Current(); prepared.valid && prepared.dofCamera) {
				f.dofNear = prepared.dofNear;
				f.dofFar = prepared.dofFar;
			}
			// The full-screen blur's Render (AE 108563) blurs at radius 2 or more while Main::RenderWorld saw the camera move. CS drives
			// RenderWorld, so it keeps that camera test itself.
			const auto& r = R();
			const bool gate = block->world.blurCameraGate;
			StepBlurCamera(&MainCamera(), gate);
			const bool reset = r.blurRotation == std::array<float, 3>{ kBlurCameraReset, kBlurCameraReset, kBlurCameraReset };
			f.fullBlurAtLeast2 = !reset && r.blurMoved && gate;
			f.readB = true;
		}

		void ReadEndOfFrame()
		{
			auto& f = R().frame;
			f.taa = Util::GetTemporal();
		}

		NativeSteps::Rows RowsOf(std::size_t a_effect)
		{
			NativeSteps::Rows rows;
			const auto& table = TableOf(a_effect);
			rows.count = table.count;
			for (std::uint32_t id = 0; id < table.count; ++id) {
				rows.offsets[id] = table.offsets[id];
				rows.size = (std::max)(rows.size, ((table.offsets[id] + 4u) * 4u + 15u) & ~15u);
			}
			return rows;
		}

		NativeSteps::Rows ExplicitRows(std::uint32_t a_count)
		{
			NativeSteps::Rows rows;
			rows.count = a_count;
			for (std::uint32_t row = 0; row < a_count; ++row)
				rows.offsets[row] = static_cast<std::uint8_t>(row * 4);
			rows.size = a_count * 16;
			return rows;
		}

		void SetId(NativeSteps::Rows& a_rows, std::uint32_t a_id, float a_x, float a_y, float a_z, float a_w)
		{
			if (a_id >= a_rows.count)
				return;
			const float values[4]{ a_x, a_y, a_z, a_w };
			std::memcpy(a_rows.bytes.data() + a_rows.offsets[a_id] * 4u, values, 16);
		}

		std::size_t EffectIndex(Effects::ImageSpaceEffectEnum a_effect)
		{
			const auto index = EffectIndexOf(a_effect);
			if (index < 0)
				RenderGraph::Fatal("ImageSpace", "post chain: an effect it stages is not covered");
			return static_cast<std::size_t>(index);
		}

		NativeStep Step(WorldScope a_scope, Effects::ImageSpaceEffectEnum a_effect, std::uint16_t a_variant, std::uint8_t a_group)
		{
			NativeStep step{ .key = { a_scope, a_effect, a_variant }, .group = a_group, .effect = EffectIndex(a_effect) };
			step.rows = RowsOf(step.effect);
			return step;
		}

		namespace
		{
			/** @brief a_extent(group) for the step group that holds a_key's step. */
			template <class Fn>
			Extent ExtentIn(const StepKey& a_key, Fn&& a_extent)
			{
				if (WorldStepKey(a_key))
					return a_extent(World().group);
				if (a_key.scope == WorldScope::MenuHdr || a_key.scope == WorldScope::MenuCopy)
					return a_extent(Menu().group);
				return a_extent(Chain().group);
			}
		}

		Extent InputExtent(const StepKey& a_key, std::uint32_t a_slot)
		{
			return ExtentIn(a_key, [&](const auto& a_group) { return a_group.InputExtent(a_key, a_slot); });
		}

		Extent OutputExtent(const StepKey& a_key)
		{
			return ExtentIn(a_key, [&](const auto& a_group) { return a_group.OutputExtent(a_key); });
		}

		void SetBlurCs(NativeStep& a_step, bool a_vertical, std::uint32_t a_grid)
		{
			const auto [w, h] = InputExtent(a_step.key, 0);
			const auto [ow, oh] = OutputExtent(a_step.key);
			a_step.rows = ExplicitRows(2);
			SetId(a_step.rows, 0, 1.0f / ow, 1.0f / oh);
			SetId(a_step.rows, 1, (w - 1.0f) / w, (h - 1.0f) / h);
			// The dispatch covers the input: one group per line along the blur, GRIDSIZE texels per group across it.
			const auto x = static_cast<std::uint32_t>(w), y = static_cast<std::uint32_t>(h);
			a_step.groups = a_vertical ? std::array<std::uint32_t, 3>{ x, (y + a_grid - 1) / a_grid, 1 } : std::array<std::uint32_t, 3>{ (x + a_grid - 1) / a_grid, y, 1 };
		}

		std::vector<NativeStep> CompositeSteps(const ImageSpaceFrame& a_f)
		{
			std::vector<NativeStep> steps;
			if (!a_f.volumetric)
				return steps;
			auto vl = Step(WorldScope::Composite, Effects::ISCompositeVolumetricLighting, static_cast<std::uint16_t>(a_f.vlParity), ChainGroup::kComposite);
			// An explicit setter (AE 108775 and its forms) copies one row.
			vl.rows = ExplicitRows(1);
			SetId(vl.rows, 0, a_f.vlColour[0], a_f.vlColour[1], a_f.vlColour[2], 1.0f);
			steps.push_back(std::move(vl));
			return steps;
		}

		bool Stage(const NativeStep& a_step)
		{
			ZoneScopedN("CS.PostNative.Stage");
			StepSource::SetRows(a_step.rows);
			const ArmedStep armed(a_step.effect, ShaderOf(a_step.effect));
			return WorldStepKey(a_step.key) ? StageWorldKey(a_step.key, a_step.effect, a_step.groups) :
			                                  StageChainKey(a_step.key, a_step.group, a_step.effect, a_step.groups);
		}

		void KeepTargets(std::int32_t a_target)
		{
			auto& shadow = RE::BSGraphics::RendererShadowState::GetSingleton()->GetRuntimeData();
			bool changed = false;
			for (std::uint32_t i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
				const auto want = i == 0 && a_target >= 0 ? static_cast<RE::RENDER_TARGET>(a_target) : RE::RENDER_TARGET::kNONE;
				changed |= shadow.renderTargets[i] != want || shadow.setRenderTargetMode[i] != RE::BSGraphics::SetRenderTargetMode::SRTM_NO_CLEAR;
				shadow.renderTargets[i] = want;
				shadow.setRenderTargetMode[i] = RE::BSGraphics::SetRenderTargetMode::SRTM_NO_CLEAR;
			}
			if (shadow.depthStencil != static_cast<std::uint32_t>(-1)) {
				shadow.depthStencil = static_cast<std::uint32_t>(-1);
				changed = true;
			}
			if (changed) {
				shadow.cubeMapRenderTarget = static_cast<std::uint32_t>(-1);
				shadow.stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
			}
		}

		void RunHdr(std::int32_t a_output)
		{
			ZoneScopedN("CS.PostNative.Hdr");
			auto& r = R();
			if (Usable() && Frame::PostChain::LuminanceLevels() != RaisedShape().luminanceLevels)
				RaiseShape("ImageSpace: the HDR effect's luminance chain changed");
			const auto levels = HeldLevels();
			if (levels == 0) {
				Frame::Driver::NoteStepLag(Frame::SegmentId::Ui, IS().post[static_cast<std::size_t>(Chain().group.PartOf(1))].id, "the HDR effect");
				return;
			}
			// The adaptation reset follows the snapshot's count: the first HDR effect after the count moved resets, however often a
			// snapshot renders and whatever frames without the effect came between.
			if (const auto* block = NativeBlock(); block && block->adaptResets != r.adaptResets) {
				r.state.resetPending = true;
				r.adaptResets = block->adaptResets;
			}
			EnterScope();
			{
				const ChainHdrGuard chain;
				for (const auto& step : HdrSteps({}, r.frame, r.state, levels))
					Stage(step);
				LeaveScope();
			}
			KeepTargets(a_output);
		}

		bool RunMenuHdr(std::int32_t a_source, std::int32_t a_final, const MenuOverride& a_override)
		{
			ZoneScopedN("CS.PostNative.MenuHdr");
			auto& r = R();
			auto f = r.frame;
			if (!f.read)
				return false;
			MenuData(a_override, f);
			const auto held = Menu().group.Held(0);
			if (!Menu().group.Registered())
				return true;
			if (!held || !held->levels) {
				Frame::Driver::NoteStepLag(Frame::SegmentId::Ui, IS().post[static_cast<std::size_t>(Menu().group.PartOf(0))].id, "a menu's HDR effect");
				return true;
			}
			EnterScope();
			if (RenderGraph::Engine::TonemapCallSite(static_cast<std::uint32_t>(a_source), static_cast<std::uint32_t>(a_final))) {
				for (const auto& step : MenuHdrSteps(f, r.menuState, a_source, a_final, held->levels)) {
					StepSource::SetRows(step.rows);
					{
						const ArmedStep armed(step.effect, ShaderOf(step.effect));
						StageMenuKey(step.key, true, step.effect);
					}
				}
			}
			LeaveScope();
			KeepTargets(a_final);
			return true;
		}

		bool RunLocalMap(const LocalMapForm& a_form)
		{
			ZoneScopedN("CS.PostNative.LocalMap");
			using T = RE::RENDER_TARGET;
			auto step = Step(WorldScope::MenuCopy, Effects::ISLocalMap, Variant::InOut(T::kLOCAL_MAP_SWAP, T::kLOCAL_MAP), 0);
			// CS's shader has three rows the engine's does not know: the map's form, then Local Map Enhanced's look in two.
			step.rows = ExplicitRows(4);
			SetId(step.rows, 0, a_form.texel[0], a_form.texel[1]);
			SetId(step.rows, 1, a_form.look.colour ? 1.0f : 0.0f, a_form.look.round ? 1.0f : 0.0f, a_form.fogOfWar ? 0.0f : 1.0f, a_form.look.minOpacity);
			SetId(step.rows, 2, a_form.look.enhanced ? 1.0f : 0.0f, a_form.look.brightness, a_form.look.saturation, a_form.look.warmth);
			SetId(step.rows, 3, a_form.look.paper, a_form.look.outline);
			// As the engine's RenderEffect: one effect scope, whose end runs the staged step at the ImageSpace anchor.
			EnterScope();
			if (IS().scopeDepth == 0)
				return false;
			StepSource::SetRows(step.rows);
			{
				const ArmedStep armed(step.effect, ShaderOf(step.effect));
				StageMenuKey(step.key, true, step.effect);
			}
			LeaveScope();
			return true;
		}

		bool HasFrame(std::string_view a_what)
		{
			const auto& f = R().frame;
			const char* why = !f.read                     ? "the frame has no ImageSpace inputs from the game" :
			                  !f.readB                    ? "the frame's inputs at the post chain's start were not read" :
			                  !Chain().group.Registered() ? "the post chain's steps are not registered" :
			                                                nullptr;
			if (why)
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, Frame::SegmentId::Ui, fmt::format("{}: {}; nothing is drawn", a_what, why));
			return !why;
		}

		void RunEndOfFrame(std::int32_t a_source, std::int32_t a_final)
		{
			ZoneScopedN("CS.PostNative.EndOfFrame");
			auto& r = R();
			auto& f = r.frame;
			for (std::uint32_t slot = 0; slot < Slot::kCount; ++slot)
				if (const char* why = (f.slots >> slot & 1u) ? SlotGap(f, slot) : nullptr) {
					Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, Frame::SegmentId::Ui, fmt::format("end-of-frame slot {} is not drawn: {}", slot, why));
					f.slots &= static_cast<std::uint8_t>(~(1u << slot));
				}
			const auto route = RouteOf(f, a_source, a_final, SpareTarget());
			EnterScope();
			for (const auto slot : route.pre)
				RunSlot(slot, false);
			LeaveScope();
			if (f.hdr) {
				ZoneScopedN("CS.PostNative.TonemapCallSite");
				if (RenderGraph::Engine::TonemapCallSite(static_cast<std::uint32_t>(route.hdrSource), static_cast<std::uint32_t>(route.hdrOut)))
					RunHdr(route.hdrOut);
			} else {
				EnterScope();
				Stage(Step(WorldScope::HdrCopy, Effects::ISCopy, 0, ChainGroup::kHdrCopy));
				LeaveScope();
			}
			EnterScope();
			const auto tail = EofTailSteps(f, route);
			SaveShot().Expect();
			for (const auto& step : tail) {
				if (step.key.scope == WorldScope::Screenshot)
					SaveShot().Offer();
				const bool queued = Stage(step);
				if (step.key.scope != WorldScope::Taa)
					continue;
				// The game asks for TAA some frames before a build with its pass runs. Those frames write no history.
				if (!queued) {
					r.taaHistory.Stale();
				} else if (step.reset) {
					step.reset->Served();
					static std::uint32_t s_logged = 0;
					if (s_logged < 64) {
						++s_logged;
						logger::info("[ORG] TAA: frame {} starts the history again", Frame::Driver::Current().frame);
					}
				}
			}
			for (const auto slot : route.ldr)
				RunSlot(slot, true);
			// Each frame draws the underwater mask over what the mask holds, and rain and snow leave out what it marks. The game clears it
			// only after its own depth of field (AE 107385), which most frames at the waterline don't draw.
			if (std::exchange(Start().maskDrawn, false)) {
				constexpr float kZero[4]{};
				Native::Access::MustTake(Skeleton::ClearColour(RE::RENDER_TARGET::kUNDERWATER_MASK, kZero), "the underwater mask's clear");
			}
			LeaveScope();
			if (f.screenshot)
				globals::game::renderer->UpdateViewPort(0, 0, false);
			KeepTargets(a_final);
		}

		/**
		* @brief The pre-tonemap composites. The engine's indirect lighting and image-based lens flares have no steps: either one on is an
		* error.
		*/
		void RunComposites()
		{
			auto& r = R();
			if (!HasFrame("the pre-tonemap composites"))
				return;
			if (r.frame.sil || r.frame.iblf)
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, Frame::SegmentId::Ui,
					fmt::format("{} on, which CS does not draw", r.frame.sil ? "the engine's screen-space indirect lighting (SIL) is" :
																			   "the engine's image-based lens flares (ToggleIBLF) are"));
			StageScope(CompositeSteps(r.frame));
			// The composite (AE 107213) unbinds its target and resets the blend mode.
			KeepTargets(-1);
			ResetAlphaBlend();
		}

		void RunNativeBody(std::uint32_t a_target)
		{
			ZoneScopedN("CS.PostNative.Body");
			auto& r = R();
			if (r.frame.volumetric) {
				VolumetricLightingPasses::Get().ApplyNative();
				r.frame.volumetric = VolumetricLightingPasses::NativeDrawn();
				r.frame.vlParity = Frame::PostChain::VolumetricParity();
			}
			{
				ZoneScopedN("CS.PostNative.LensFlares");
				RunLensFlares();
			}
			RunComposites();
			const auto endOfFrame = [&] { Frame::PostChain::RunEndOfFrame(RE::RENDER_TARGET::kMAIN, static_cast<std::int32_t>(a_target)); };
			if (globals::features::upscaling.loaded)
				Upscaling::AroundEndOfFrame(endOfFrame);
			else {
				// What Upscaling does around the effects for the rest of the frame: the anchor and the clean scene.
				FrameAnchors::Run(FrameAnchors::Anchor::PostProcessing);
				endOfFrame();
				globals::features::screenshotFeature.SnapshotCleanSceneOnGraph();
			}
		}
	}
}
