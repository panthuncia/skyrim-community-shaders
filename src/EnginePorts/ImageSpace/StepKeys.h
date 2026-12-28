#pragma once

// What identifies a step: its scope, its effect and its variant (StepVariants.h).

#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/StepVariants.h"

#include <compare>
#include <cstdint>

namespace RenderGraph::Engine::ImageSpace
{
	static_assert(RE::RENDER_TARGET::kTOTAL <= 0x7e, "Variant::InOut has seven bits for the read target, and its 0x7e is kLoadedSource");

	/** @brief Where a step is drawn: the engine scope or call whose draws it takes. Set by the scopes' hooks. */
	enum class WorldScope : std::uint8_t
	{
		None,
		Reflections,    // 100428 / 107146
		Ssao,           // RenderSSAO's first call (100520 / 107245)
		Snow,           // the kMAIN copy into kSNOW_SWAP, which the composite reads
		SsaoComposite,  // RenderSSAO's second call
		WaterBlend,
		// The world post chain's steps (ChainSteps.cpp).
		Composite,  // 99024 / 105675
		PreSlot,    // 99023 / 105674
		HdrCopy,    // when HDR is off
		Hdr,        // downsample, luminance, adaptation, bright pass and blur
		Tonemap,
		Taa,
		Screenshot,
		LdrSlot,    // after the tonemap (usesLDR)
		LensFlare,  // BSLensFlare's frame function (SE 100274), before the composites
		// The pre-depth stage's water effects (StartSteps.cpp).
		WaterDisplacement,  // 31385 / 32176
		FlowCopy,           // 35561 / 36560
		UnderwaterMask,     // ISUnderwaterMask over each water shape near the camera (AE 32225, from Main::RenderWaterEffects)
		// The menu and loading screen composites (MenuSteps.cpp).
		MenuHdr,   // inside UI3DSceneManager::Render
		MenuCopy,  // ImageSpaceManager::RenderEffect with ISCopy
	};

	struct StepKey
	{
		WorldScope scope = WorldScope::None;
		Effects::ImageSpaceEffectEnum effect = Effects::ISCopy;
		std::uint16_t variant = 0;

		friend auto operator<=>(const StepKey&, const StepKey&) = default;
	};
}
