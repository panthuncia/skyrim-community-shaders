#pragma once

// Effect shader pass descriptors and the variants DCLF cannot draw. Pure functions of the capture records, safe on any thread.

#include <array>
#include <cstdint>
#include <string_view>
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace SceneRenderer
{
	struct LightingDescriptors;
	enum class Ineligible : std::uint8_t;
	namespace Api
	{
		class InstallContext;
	}
	namespace SceneCapture
	{
		struct PropertyRecord;
		struct LeafView;
	}
}

namespace DCLF::Features::Effects
{
	/**
	 * @brief Builds the pass and shader descriptors as GetRenderPasses (0x1414bd890) and FUN_1414bde90 would.
	 * Returns why the pass stays native, or None.
	 */
	Ineligible DeriveEffectDescriptors(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf, LightingDescriptors& a_out);

	/**
	 * @brief The descriptors of a sky-object pass (property flag bit 45), which the world refuses as a variant: GetRenderPasses gives it
	 * accumulation hint 0x12, and the sky family draws it at the head of geometry group 13. EffectVariant for a pass that is not a sky
	 * object or has another variant.
	 */
	Ineligible DeriveSkyEffectDescriptors(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf, LightingDescriptors& a_out);

	/** @brief Effect variants DCLF does not draw. */
	enum EffectVariantBit : std::uint32_t
	{
		kEffectVariantShape = 1u << 0,          // a geometry type without a vertex and index buffer of its own
		kEffectVariantSkinned = 1u << 1,        // a skin while the Skinned class is off
		kEffectVariantDecal = 1u << 2,          // kDecal / kDynamicDecal that registers no pass
		kEffectVariantSkyObject = 1u << 3,      // bit 45: hint 0x12, geometry group 13
		// Particle rejection causes, see ParticleRejectionOf.
		kEffectVariantParticle = 1u << 4,
		kEffectVariantParticleClass = 1u << 5,
		kEffectVariantParticleData = 1u << 6,
		kEffectVariantParticleAligned = 1u << 7,
		kEffectVariantParticleDecal = 1u << 8,
		kEffectVariantCount = 9
	};
	constexpr std::array<std::string_view, kEffectVariantCount> kEffectVariantNames{ "shape", "skinned", "decal", "sky-object",
		"particle: not ported", "particle: class", "particle: no data", "particle: aligned", "particle: decal" };
	inline constexpr std::uint32_t kEffectVariantParticles = kEffectVariantParticle | kEffectVariantParticleClass | kEffectVariantParticleData |
	                                                         kEffectVariantParticleAligned | kEffectVariantParticleDecal;
	std::uint32_t EffectVariantsOf(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf);
	/** @brief Needs the property's kSkinned and a skinned vertex description, as FUN_1414bde90 does, and a skin instance. */
	bool EffectSkinned(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf);
	/** @brief Returns 0 when the particle pass is taken. */
	std::uint32_t ParticleRejectionOf(const SceneCapture::LeafView& a_leaf, std::uint64_t a_flags);
}
