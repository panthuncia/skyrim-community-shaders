#pragma once

// Ports of the engine's pass and shader-descriptor selection: why an object is not drawn, the Lighting descriptors DCLF draws it with,
// LOD fades and particle acceptance. Pure functions of the capture records, run on the scene-work thread and its pool.
// Not pure: LayerPropertyOf and LodFadeNodeOf read the engine's objects as they are now. Call them only where those may be read: in a
// hook or a capture on the game thread, in a sampling job of the values (SceneValueLane.cpp), or for a menu's objects. The render
// thread samples the LOD fade inputs.

#include <array>
#include <cstdint>
#include <string_view>

#include "SceneRenderer/Api/FrameValues.h"
#include "SceneRenderer/Scene/Model/Records.h"
#include "SceneRenderer/Shading/LodFade.h"

namespace SceneRenderer::SceneCapture
{
	struct PropertyRecord;
	struct LeafView;
	struct AlphaRecord;
}

namespace SceneRenderer
{
	/** @brief Why an object is not drawn, or not by the main pass. */
	enum class Ineligible : std::uint8_t
	{
		None,
		NotTriShape,        // BSDynamicTriShape, LOD shapes, ...
		Skinned,            // has a skin instance
		NoRendererData,     // no GPU buffers yet
		NotLightingShader,  // effect, water, sky, grass, ...
		Technique,          // technique outside the supported set
		AlphaBlend,         // transparency
		Decal,              // decal batches
		UnsupportedParent,  // a blended leaf under a BSOrderedNode (its opaque children are eligible)
		Hidden,             // app-culled or hidden this frame (per frame)
		Actor,              // part of an actor's 3D
		Lod,                // object or landscape LOD
		UnstableBuffer,     // a buffer the render graph cannot make stable (the game can map it)
		SkinShape,          // a skin the skinned path does not take: dismember instance, several partitions, too many bones
		Billboard,          // under an NiBillboardNode (the main cull turns it to the camera)
		Switch,             // under an NiSwitchNode not selecting it (or its leaves not admitted: Features/SwitchNodes)
		MultiIndex,         // BSMultiIndexTriShape: its main pass is the engine's (the snow layer), its shadow a tri-shape's
		EffectOpaque,       // an effect without a blending alpha property
		EffectVariant,      // an effect permutation not ported
		WaterVariant,       // water the port does not draw: wading, a bad stencil bit, lights without Light Limit Fix
		EmptyOverlay,       // a RaceMenu overlay layer with nothing on it, whose draw changes no pixel
		Count
	};

	constexpr std::array<std::string_view, static_cast<std::size_t>(Ineligible::Count)> kIneligibleNames{
		"eligible",
		"not-trishape",
		"skinned",
		"no-renderer-data",
		"not-lighting-shader",
		"technique",
		"alpha-blend",
		"decal",
		"unsupported-parent",
		"hidden",
		"actor",
		"lod",
		"unstable-buffer",
		"skin-shape",
		"billboard",
		"switch",
		"multi-index",
		"effect-opaque",
		"effect-variant",
		"water-variant",
		"empty-overlay",
	};

	/** @brief The engine's alphaBlendWriteMode for the blended group. AE 106584 sets 11 before AE 106585's draws. */
	inline constexpr std::uint32_t kForwardWriteMode = 11;

	struct LightingDescriptors
	{
		std::uint32_t technique = 0;  // descriptor bits 24-29, as GetRenderPasses selects it
		std::uint32_t pass = 0;       // BSRenderPass::passEnum - 0x4800002D, before the VS/PS split
		std::uint32_t vertex = 0;     // final descriptors, as the native deferred draw looks shaders up
		std::uint32_t pixel = 0;
		std::uint32_t rawVertex = 0;  // what BeginTechnique receives, before State::ModifyShaderLookup
		std::uint32_t rawPixel = 0;
		std::uint32_t derivedPass = 0;  // kNotDerived if it cannot be derived
		// The technique behind Ineligible::Technique, or kRefractionReject.
		std::uint32_t rejectedTechnique = 62;  // 62 means never set, so an empty field cannot read as none
		// Decal group: 1 for hint 2 opaque, 2 for hint 3 blended, with the blend modes the group function and SetupGeometry leave.
		// The depth-bias mode is frame state.
		std::uint32_t decalGroup = 0;
		std::uint32_t decalBlendMode = 0;
		std::uint32_t decalWriteMode = 0;
		// An opaque object, hint 0, drawn through decal group 1 without depth bias.
		bool opaqueInDecalGroup = false;
		// The terrain group under Terrain Blending: 1 kMultiTextureLandscape, 2 kNoTransparencyMultiSample, sorted as its hook sorts them.
		std::uint32_t terrainGroup = 0;
		// A blended object the forward epoch draws, with the engine's alphaBlendMode and depth flags.
		bool forward = false;
		std::uint32_t forwardBlendMode = 0;
		std::uint32_t forwardWriteMode = kForwardWriteMode;
		bool forwardDepthTest = false, forwardDepthWrite = false;
		bool wireframe = false;  // only the triangles' edges (kRasterWireframe)
		// The key draws both faces whatever the property's kTwoSided, for a port whose quads always face the camera.
		bool twoSided = false;
		// A first-person effect decal drawn forward, with its decal group.
		std::uint32_t forwardDecalGroup = 0;
		// Drawn as GetRenderPasses' Utility RENDER_NORMAL pass, with the FALLOFF (bit 16) and CLAMP (bit 13) variants.
		// Its Lighting descriptors are never drawn.
		bool refraction = false;
		bool refractionFalloff = false, refractionClamp = false;
		// A material port's object kind, 0 for Lighting. Pass and descriptors come from its shader, and technique is 0.
		std::uint8_t port = 0;
		// A port's own key bits, put in its program family's spare bits (kProgramFamilySpareBits of them).
		std::uint8_t familyKeyBits = 0;
		// ProjectedUV needs the per-object texture matrix, pixel parameters and projected textures.
		bool projectedUV = false;
	};

	/** @brief rejectedTechnique for the refraction rejection, which has no technique. */
	inline constexpr std::uint32_t kRefractionReject = 63;

	/** @brief derivedPass when the derivation rejected the object. */
	inline constexpr std::uint32_t kNotDerived = ~0u;

	/** @brief Bits a registered pass supplies over the derivation: DoAlphaTest (20), which also follows an early-Z global, screen-door fade (23) and the snow bits 19 and 21. */
	inline constexpr std::uint32_t kRegisteredPassBits = (1u << 20) | (1u << 23) | (1u << 19) | (1u << 21);
	/**
	 * @brief The light-independent shadow bits GetRenderPasses (AE 106516) would set. DefShadow alone adds one shadow light,
	 * which makes the technique bind the shadow mask. BuildDrawsCS decides per frame. a_property is a layer's property, or null.
	 */
	std::uint32_t StaticShadowBits(const SceneCapture::LeafView& a_leaf, bool a_settled, const SceneCapture::PropertyRecord* a_property = nullptr);
	inline constexpr std::uint32_t kShadowDirBit = 0x2000u;
	/**
	 * @brief The sun's bit for every Lighting pass of a sunlit interior, else 0. The engine's light selection leaves the sun's shadow out
	 * there, whatever the pass, and a pass without the bit takes the sun through walls. DefShadow stays StaticShadowBits', since it also
	 * lets a pass have local shadow lights.
	 */
	std::uint32_t SunlitInteriorBits();
	/** @brief The accumulation hint of a multi-index shape's layer passes (AE 106570, read by AE 107637). */
	inline constexpr std::uint32_t kLayerHint = 12;
	/** @brief A BSMultiIndexTriShape's additional property, as AE 106570 takes it. Null otherwise or without a second index list. */
	RE::BSShaderProperty* LayerPropertyOf(const RE::BSGeometry& a_geometry);
	inline constexpr std::uint32_t kShadowBits = 0x61c0u;  // ShadowDir, DefShadow and the shadow light count

	/** @brief Render thread. This frame's inputs, from the main camera and the engine's settings. */
	LodFadeFrame SampleLodFadeFrame();
	/** @brief Render thread. This frame's decal fade thresholds, from the engine's settings. */
	DecalFadeFrame SampleDecalFadeFrame();
	/** @brief The draw's LOD fade word: LOD type and which fades apply. */
	inline constexpr std::uint32_t kLodFadeSpecular = 1u << 4;  // MaterialData.y, and SSRParams.w with kLodFadeSsr
	inline constexpr std::uint32_t kLodFadeEnvmap = 1u << 5;    // MaterialData.x
	inline constexpr std::uint32_t kLodFadeSsr = 1u << 6;       // the pass writes SSRParams.w, render flag 2 clear
	/**
	 * @brief The fade node's world bound centre, with the LOD type in w, plus kLodFadeHeld when fades do not apply and kLodFadeDecal for a
	 * decal that fades. w < 0 means no fade node, and kLodFadeNodeless is a decal without one. kIgnoreFade nodes are skipped by BSFadeNode::OnVisible. a_property is a_geometry's shader property or
	 * its layer's. The node is read only through Lifetime::FadeNodeOf: one off a_geometry's chain counts as none.
	 */
	std::array<float, 4> LodFadeNodeOf(const RE::NiAVObject& a_geometry, const RE::BSShaderProperty* a_property);
	/**
	 * @brief LodFadeNodeOf from values: the property's flags, the fade node's centre (null without a node), its LOD type byte (+0x153),
	 * kIgnoreFade, and whether the property is a Lighting one.
	 */
	std::array<float, 4> LodFadeNodeRow(std::uint64_t a_propertyFlags, const float* a_centre, std::uint8_t a_lodTypeByte, bool a_ignoreFade, bool a_lighting);

	/** @brief The technique GetRenderPasses selects from the property flags. */
	std::uint32_t SelectLightingTechnique(std::uint64_t a_flags);
	/** @brief The batch list a Lighting or water pass goes to within its group, as the engine's registration picks it. */
	inline std::uint32_t SubPassOf(bool a_alphaTesting, std::uint64_t a_propertyFlags)
	{
		constexpr std::uint64_t kFlagList4 = 1ull << 54;  // list 4 on its own
		constexpr std::uint64_t kFlagList2 = 1ull << 36;  // adds 2
		if (a_propertyFlags & kFlagList4)
			return 4;
		return ((a_propertyFlags & kFlagList2) ? 2u : 0u) | (a_alphaTesting ? 1u : 0u);
	}
	/**
	 * @brief The descriptor BSLightingShader::SetupTechnique (AE 107297) draws a pass with.
	 * LODLandNoise (18) becomes LODLand (9) unless the land noise global (AE 390937) is set.
	 * ParallaxOcc (7) becomes None (0) unless the parallax occlusion global (AE 391632) is set.
	 */
	std::uint32_t SetupTechniqueDescriptor(std::uint32_t a_pass);
	/** @brief SetupTechnique's VS/PS split, then State::ModifyShaderLookup. The pixel Deferred bit only when a_deferred. */
	void LightingShaderDescriptors(std::uint32_t a_pass, bool a_deferred, std::uint32_t& a_vertex, std::uint32_t& a_pixel);
	/** @brief The pixel descriptor's Deferred bit, the G-buffer variant. */
	inline constexpr std::uint32_t kLightingPixelDeferred = 1u << 4;
	/** @brief Whether the water reflection's cube map draws this technique. */
	inline constexpr bool LodLightingTechnique(std::uint32_t a_passDescriptor)
	{
		const std::uint32_t technique = (a_passDescriptor >> 24) & 0x3f;
		return technique == 9 || technique == 13 || technique == 15 || technique == 18;
	}
	constexpr std::array<std::string_view, 20> kLightingTechniqueNames{ "none", "envmap", "glowmap", "parallax", "facegen",
		"facegenRGBTint", "hair", "parallaxOcc", "MTLand", "LODLand", "snow", "multilayerParallax", "treeAnim", "LODObjects",
		"multiIndexSparkle", "LODObjectHD", "eye", "cloud", "LODLandNoise", "MTLandLODBlend" };
	inline constexpr std::uint32_t kLightingTechniqueHair = 6;
	static_assert(kLightingTechniqueNames[kLightingTechniqueHair] == "hair");
	/** @brief A Lighting pass descriptor's technique. */
	constexpr std::uint32_t LightingTechniqueOf(std::uint32_t a_passDescriptor) { return (a_passDescriptor >> 24) & 0x3f; }
	inline std::string_view LightingTechniqueName(std::uint32_t a_technique)
	{
		if (a_technique == kRefractionReject)
			return "refraction";
		return a_technique < kLightingTechniqueNames.size() ? kLightingTechniqueNames[a_technique] : "?";
	}

	/** @brief A member's main pass built from the object alone: what GetRenderPasses would register. */
	struct AccumulatedPass
	{
		std::uint32_t technique = 0;  // key minus the Lighting base, which SetupTechnique receives
		std::uint32_t subPass = 0;    // PassGroup list 0-4. The renderer alpha-tests 1, 3 and 4.
		std::uint32_t passEnum = 0;   // diagnostics only
		// BSRenderPass+0x1C: the batch renderer's geometry group, and which decal group for decals.
		std::uint32_t hint = 0;
		// A synthetic pass whose technique carries the sun's bits, for the GPU to drop on a cascade miss.
		bool sunTest = false;
		// A resident pass. The accumulate phase patches its record once and keeps the patch.
		bool resident = false;
		// Its pass only while its fade node fades (BlendFading, DecalFading). Another one follows when the fade settles.
		bool fading = false;
		// A resident pass under a fade root: the distance BuildDraws tests, or 0 when no test is needed.
		float fadeDistance = 0.0f;
		// A resident tree pass: BuildDraws applies BSTreeNode::OnVisible's height test.
		bool heightTest = false;
	};

	/** @brief A membership pass's derived descriptor with the inputs it came from. Derived again when any input differs. */
	struct MembershipDerived
	{
		const void* property = nullptr;
		const void* material = nullptr;
		std::uint64_t flags = 0;
		bool vertexColors = false;  // the mesh's (LeafView::VertexColors)
		std::uint32_t derivedPass = kNotDerived;

		bool operator==(const MembershipDerived&) const = default;
	};

	inline constexpr std::uint32_t kPassDoAlphaTest = 1u << 20;
	inline constexpr std::uint32_t kPassAdditionalAlphaMask = 1u << 23;  // screen-door fade
	inline constexpr std::uint32_t kPassProjectedUV = 1u << 15;

	/**
	 * @brief Hair (6) with ProjectedUV. SetupGeometry writes the projected-UV constants for every technique but Hair, so the native draw
	 * uses stale ones. DCLF draws such hair without projection.
	 */
	inline bool HairProjection(std::uint32_t a_descriptor)
	{
		return LightingTechniqueOf(a_descriptor) == kLightingTechniqueHair && (a_descriptor & kPassProjectedUV) != 0;
	}

	/**
	 * @brief The descriptor DCLF draws a pass in batch list a_subPass with. The renderer alpha-tests lists 1, 3 and 4 whatever the technique says.
	 * GetRenderPasses' DoAlphaTest flickers with the early-Z global, blending and fades while the pixels do not, so DCLF always adds the discard there.
	 */
	inline std::uint32_t DrawnPassDescriptor(std::uint32_t a_descriptor, std::uint32_t a_subPass)
	{
		if (HairProjection(a_descriptor))
			a_descriptor &= ~kPassProjectedUV;
		return (a_subPass == 1 || a_subPass == 3 || a_subPass == 4) ? (a_descriptor | kPassDoAlphaTest) : a_descriptor;
	}

	/** @brief GetRenderPasses' hint for a fading pass: geometry group 7, drawn blended just before the blended list. */
	inline constexpr std::uint32_t kFadingHint = 9;

	/**
	 * @brief Whether GetRenderPasses (AE 106516) gives a main pass hint 9: its fade node is fading, and it is not a decal, refraction,
	 * bit-19 property or a screen-door fade of an unblended property. The engine then draws it blended, without depth write or shadow bits.
	 */
	bool BlendFading(const SceneCapture::LeafView& a_leaf, const SceneCapture::PropertyRecord* a_property);

	/**
	 * @brief Whether GetRenderPasses blends an opaque decal (hint 3 in place of 2) because its fade node is fading. It does so whether or not the
	 * object under it fades by screen door.
	 */
	bool DecalFading(const SceneCapture::LeafView& a_leaf, const SceneCapture::PropertyRecord* a_property);

	/**
	 * @brief The native main pass's descriptors, derived without running GetRenderPasses. Returns why the object is not drawn, or None.
	 * Camera-independent.
	 *
	 * @param a_accumulated This frame's accumulated pass, or null. Supplies kRegisteredPassBits.
	 * @param a_layer a_property is the geometry's layer, drawn with hint 12.
	 */
	Ineligible DeriveLightingDescriptors(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf,
		const AccumulatedPass* a_accumulated, LightingDescriptors& a_out, bool a_layer = false);

	/**
	 * @brief alphaBlendMode as BSShader's alpha setup (AE 108321) picks it from a blending NiAlphaProperty, or 0 for pairs it leaves alone.
	 */
	std::uint32_t AlphaBlendModeOf(const SceneCapture::AlphaRecord& a_alpha);

	/** @brief AlphaBlendModeOf for an NiAlphaProperty's flags. */
	std::uint32_t AlphaBlendModeOf(std::uint16_t a_alphaFlags);

	/**
	 * @brief The alphaBlendMode a blending object is drawn with. For a pair the engine's setup leaves alone, the engine draws with the mode
	 * of whatever it drew before, so the look depends on the draw order. Here such a pair always takes the closest of the engine's modes:
	 * One, Zero replaces, a One destination adds, a SrcColor destination multiplies, and the rest blend alpha over.
	 */
	std::uint32_t DrawnBlendModeOf(const SceneCapture::AlphaRecord& a_alpha);

	/** @brief DrawnBlendModeOf for an NiAlphaProperty's flags. */
	std::uint32_t DrawnBlendModeOf(std::uint16_t a_alphaFlags);

	/** @brief Whether a geometry type is a particle type, kParticles or kStripParticles. */
	inline constexpr bool ParticleGeometryType(std::uint8_t a_type) { return a_type == 1 || a_type == 2; }
	/** @brief kMultiIndexTriShape or kLODMultiIndexTriShape: a second index list and property for the layer. */
	inline constexpr bool MultiIndexGeometryType(std::uint8_t a_type) { return a_type == 6 || a_type == 7; }
	/** @brief kMeshLODTriShape or kLODMultiIndexTriShape: a triangle count for each of three levels, stored on the shape. */
	inline constexpr bool LevelGeometryType(std::uint8_t a_type) { return a_type == 5 || a_type == 6; }
	/** @brief kLines or kDynamicLines: a line list. */
	inline constexpr bool LineGeometryType(std::uint8_t a_type) { return a_type == 12 || a_type == 13; }
	/** @brief kDynamicTriShape or kDynamicLines: the positions are the shape's own CPU data, beside a static vertex buffer. */
	inline constexpr bool DynamicGeometryType(std::uint8_t a_type) { return a_type == 4 || a_type == 13; }
	/**
	 * @brief Whether the engine draws a_type from the vertex and index buffer of its renderer data and nothing else: every triangle
	 * shape but the dynamic ones, whose positions come from elsewhere, and the instanced ones, and the line lists.
	 */
	inline constexpr bool IndexedGeometryType(std::uint8_t a_type) { return a_type == 3 || (a_type >= 5 && a_type <= 9) || a_type == 12; }
	/**
	 * @brief The palette rows class of a member's block. Only a skinless leaf whose capture is a complete particle system qualifies:
	 * an NiParticleSystem with particle data and a capacity.
	 * A world-space system's transform is the identity with its parent's scale (AE 74510).
	 */
	Api::FrameValueItemClass PaletteItemClassOf(const SceneCapture::LeafView& a_leaf);
}
