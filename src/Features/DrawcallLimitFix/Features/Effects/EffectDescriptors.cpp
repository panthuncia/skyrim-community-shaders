// Decides whether an Effect shader pass can be drawn by DCLF, and builds its shader descriptors to match the engine's.
// Pure functions of the records and the live toggles.

#include "Features/DrawcallLimitFix/Features/Effects/EffectDescriptors.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Settings/Toggles.h"
#include "Features/DrawcallLimitFix/Features/Effects/EffectConstants.h"
#include "SceneRenderer/Api/Feature.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Features::Effects
{
	namespace
	{
		using Flag = RE::BSShaderProperty::EShaderPropertyFlag;

		constexpr std::uint64_t Bit(Flag a_flag) { return static_cast<std::uint64_t>(a_flag); }

		struct EffectDraw
		{
			bool decal = false;
			bool blending = false;
			bool opaque = false;
			bool particles = false;
			std::uint32_t blendMode = 0;
		};

		// Returns why the pass is not drawn, or None with a_draw filled in.
		Ineligible EffectDrawOf(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf, EffectDraw& a_draw)
		{
			const std::uint64_t f = a_property.flags;
			const auto* alpha = a_leaf.alpha;
			const std::uint32_t variants = EffectVariantsOf(a_property, a_leaf);
			if (variants)
				return Ineligible::EffectVariant;
			// The engine uses hint 1 for blended passes, hint 0 for opaque, and hints 2 and 3 for opaque and blended decals.
			// Decals land in DCLF's decal groups 1 and 2. Only the alpha property makes a decal a blended one: an opaque decal is drawn
			// without the alpha setup, so its material's alpha does not blend it.
			a_draw.decal = (f & (Bit(Flag::kDecal) | Bit(Flag::kDynamicDecal))) != 0;
			a_draw.blending = a_leaf.AlphaBlending();
			// A material alpha below one is blended whatever the alpha property says (GetRenderPasses, 0x1414bd890), alpha over unless the
			// property has a blend of its own (the alpha setup, FUN_14150bc80).
			const bool translucent = a_property.materialAlpha < 1.0f;
			// Opaque effects such as forge coals draw through decal group 1. Only passes that are hint 0 every frame qualify.
			// When a fade drops property alpha below one the engine blends it, but DCLF keeps it opaque (dclf-architecture.md, "Opaque effects").
			const bool opaqueEffects = Extensions::ObjectClassOn(Api::ObjectClass::OpaqueEffect);
			a_draw.opaque = !a_draw.blending && !a_draw.decal && !translucent;
			// GetRenderPasses (0x1414bd890) makes an unblended Falloff or particle pass hint 1, so it goes to the forward epoch drawn unblended.
			if (a_draw.opaque && ((f & Bit(Flag::kFalloff)) || ParticleGeometryType(a_leaf.Type())))
				a_draw.opaque = false;
			// A wireframe pass tests and writes depth whatever its flags say.
			const bool depthTestAndWrite = (f & Bit(Flag::kWireframe)) || ((f & Bit(Flag::kZBufferTest)) && (f & Bit(Flag::kZBufferWrite)));
			// The decal group tests and writes depth. A pass that leaves either out goes to the forward epoch, unblended, with its own depth state.
			if (!depthTestAndWrite)
				a_draw.opaque = false;
			if (a_draw.opaque && (!opaqueEffects || !Extensions::ObjectClassOn(Api::ObjectClass::Decal)))
				return Ineligible::EffectOpaque;
			// Everything else needs the forward epoch, as blended Lighting passes do.
			if (!a_draw.opaque && !a_draw.decal && !Extensions::ObjectClassOn(Api::ObjectClass::Forward))
				return Ineligible::AlphaBlend;
			a_draw.particles = ParticleGeometryType(a_leaf.Type());
			a_draw.blendMode = a_draw.blending ? DrawnBlendModeOf(*alpha) : (translucent && !a_draw.decal) ? 1u :
			                                                                                                 0u;
			return Ineligible::None;
		}

		// Mirrors the pass descriptor that FUN_1414bde90 builds.
		std::uint32_t EffectPassOf(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf, bool a_particles)
		{
			const std::uint64_t f = a_property.flags;
			const auto* alpha = a_leaf.alpha;
			// Read the geometry's own vertex description at +0x148. A skinned shape's renderer data has a different one or none.
			const std::uint64_t vertexDesc = a_leaf.geometry ? a_leaf.geometry->shapeVertexDesc : 0;
			using namespace EffectFlag;
			std::uint32_t d = 0;
			if (f & Bit(Flag::kVertexColors))
				d |= Vc;
			if (a_property.feature & kEffectHasSourcePath)
				d |= TexCoord | Texture;
			if (EffectSkinned(a_property, a_leaf))
				d |= Skinned;
			const bool strips = a_particles && a_leaf.Type() == static_cast<std::uint8_t>(RE::BSGeometry::Type::kStripParticles);
			if ((f & Bit(Flag::kFalloff)) && (!a_particles || strips))
				d |= Normals | Falloff;
			if (a_particles) {
				d |= strips ? StripParticles | Normals | TexCoord | Vc : Particles;
				if ((d & Texture) && a_leaf.geometry && a_leaf.geometry->particles.subtextures)
					d |= TexCoordIndex | IndexedTexture;
			}
			// Alpha property bits 1-4 are the source blend function and bits 5-8 the destination. They apply even when not blending.
			const std::uint32_t source = alpha ? (alpha->flags >> 1) & 0xF : ~0u, dest = alpha ? (alpha->flags >> 5) & 0xF : ~0u;
			if (dest == 0)
				d |= AddBlend;
			if (source == 4 && dest == 7)
				d |= MultBlendDecal;
			else if (dest == 2)
				d |= MultBlend;
			if (f & Bit(Flag::kSoftEffect))
				d |= Soft;
			if (f & Bit(Flag::kWeaponBlood))
				d |= Blood;
			// The engine also tests a global (AE 0x142033508), which is 1 in the executable and which nothing in the game writes.
			if (f & Bit(Flag::kEffectLighting))
				d |= Lighting;
			if (a_property.feature & kEffectHasGreyscalePath) {
				if (f & Bit(Flag::kGrayscaleToPaletteColor))
					d |= GrayscaleToColor;
				if (f & Bit(Flag::kGrayscaleToPaletteAlpha))
					d |= GrayscaleToAlpha;
			}
			if (f & Bit(Flag::kBillboard))
				d |= SkyObject;
			constexpr std::uint64_t kVertexNormals = 0x200800000000000ull;
			// The projection tests the vertex normals, which particles and some shapes do not have.
			if ((f & Bit(Flag::kProjectedUV)) && !a_particles && (vertexDesc & kVertexNormals) == kVertexNormals)
				d |= ProjectedUv | Normals | TexCoord;
			if ((vertexDesc & kVertexNormals) && (!alpha || (alpha->flags & (1u << 9))) && (f & Bit(Flag::kZBufferTest)) && (f & Bit(Flag::kZBufferWrite)))
				d |= MotionVectorsNormals;
			return d;
		}

		void WriteEffectDescriptors(std::uint32_t a_pass, std::uint64_t a_flags, const EffectDraw& a_draw, LightingDescriptors& a_out)
		{
			using namespace EffectFlag;
			const std::uint32_t d = a_pass;
			// Split as SetupTechnique does (FUN_141521300, FUN_141521310), then cleared as State::ModifyShaderLookup does.
			// Deferred is set on the pixel stage only for decals and opaque effects.
			constexpr std::uint32_t kPermutationBits = GrayscaleToColor | GrayscaleToAlpha | IgnoreTexAlpha;
			a_out = {};
			a_out.port = kMaterialKindEffect;
			a_out.technique = 0;
			a_out.pass = d;
			a_out.derivedPass = d;
			a_out.rawVertex = d & 0xffc7ffffu;
			a_out.rawPixel = ((d & Membrane) ? d : (d & ~Skinned)) & ~SkyObject;
			a_out.vertex = a_out.rawVertex & ~kPermutationBits;
			a_out.wireframe = (a_flags & Bit(Flag::kWireframe)) != 0;
			a_out.pixel = (a_out.rawPixel & ~kPermutationBits) | ((a_draw.decal || a_draw.opaque) ? Deferred : 0u);
			if (a_draw.opaque) {
				a_out.opaqueInDecalGroup = true;
				a_out.decalGroup = 1u;
				a_out.decalBlendMode = 0u;
				a_out.decalWriteMode = 1u;
				return;
			}
			if (a_draw.decal) {
				// Matches BSEffectShader::SetupGeometry (0x1414eab10). Write mode is 11 without MotionVectorsNormals, else 10 for opaque.
				// See the engine notes, "Decals".
				a_out.decalGroup = a_draw.blending ? 2u : 1u;
				a_out.decalBlendMode = a_draw.blendMode;
				a_out.decalWriteMode = (!a_draw.blending && (d & MotionVectorsNormals)) ? 10u : 11u;
				return;
			}
			a_out.forward = true;
			a_out.forwardBlendMode = a_draw.blendMode;
			a_out.forwardDepthTest = a_out.wireframe || (a_flags & Bit(Flag::kZBufferTest)) != 0;
			a_out.forwardDepthWrite = a_out.wireframe || (a_flags & Bit(Flag::kZBufferWrite)) != 0;
		}
	}

	bool EffectSkinned(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf)
	{
		// Use the geometry's own vertex description (+0x148), as FUN_1414bde90 does. The renderer data's reads as unskinned for skinned shapes.
		constexpr std::uint64_t kVertexSkinned = 0x1004000000000000ull;
		const std::uint64_t vertexDesc = a_leaf.geometry ? a_leaf.geometry->shapeVertexDesc : 0;
		// A shape flagged without a skin instance has no bones: the engine draws it with the last skin's. Here it is a rigid shape.
		return a_leaf.Skinned() && (a_property.flags & Bit(Flag::kSkinned)) && (vertexDesc & kVertexSkinned);
	}

	std::uint32_t ParticleRejectionOf(const SceneCapture::LeafView& a_leaf, std::uint64_t a_flags)
	{
		// Particle passes are always hint 1. The engine's alpha setup gives an unblended one the blend mode 0, so it replaces what is behind it.
		if (!Extensions::GeometryTypeOn(a_leaf.Type()))
			return kEffectVariantParticle;
		const auto* g = a_leaf.geometry;
		if (!g || !ParticleGeometryType(a_leaf.Type()) || !g->particles.system || a_leaf.Skinned())
			return kEffectVariantParticleClass;
		std::uint32_t causes = 0;
		if (!g->particles.data || !g->particles.capacity)
			causes |= kEffectVariantParticleData;
		if (g->particles.aligned && !g->particles.velocities)
			causes |= kEffectVariantParticleAligned;
		if (a_flags & (Bit(Flag::kDecal) | Bit(Flag::kDynamicDecal)))
			causes |= kEffectVariantParticleDecal;
		return causes;
	}

	std::uint32_t EffectVariantsOf(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf)
	{
		// Variants are what BSEffectShaderProperty::GetRenderPasses (0x1414bd890) and BSEffectShader's setup do that the port does not.
		const std::uint64_t f = a_property.flags;
		std::uint32_t variants = 0;
		if (ParticleGeometryType(a_leaf.Type())) {
			variants |= ParticleRejectionOf(a_leaf, f);
		} else if (!IndexedGeometryType(a_leaf.Type()) && !DynamicGeometryType(a_leaf.Type())) {
			variants |= kEffectVariantShape;
		}
		// A skin instance without the Skinned bit is a rigid skin, which the engine draws per partition with the unskinned shader.
		if (a_leaf.Skinned() && !Extensions::ObjectClassOn(Api::ObjectClass::Skinned))
			variants |= kEffectVariantSkinned;
		// kTempRefraction with kDynamicDecal registers no pass in the engine, so it stays a variant.
		if ((f & (Bit(Flag::kDecal) | Bit(Flag::kDynamicDecal))) &&
			(!Extensions::ObjectClassOn(Api::ObjectClass::Decal) || ((f & Bit(Flag::kTempRefraction)) && (f & Bit(Flag::kDynamicDecal)))))
			variants |= kEffectVariantDecal;
		if (f & Bit(Flag::kBillboard))
			variants |= kEffectVariantSkyObject;
		return variants;
	}

	Ineligible DeriveEffectDescriptors(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf, LightingDescriptors& a_out)
	{
		// See dclf-architecture.md, "The Effect shader in the forward epoch".
		EffectDraw draw;
		if (const Ineligible reason = EffectDrawOf(a_property, a_leaf, draw); reason != Ineligible::None)
			return reason;
		WriteEffectDescriptors(EffectPassOf(a_property, a_leaf, draw.particles), a_property.flags, draw, a_out);
		return Ineligible::None;
	}

	Ineligible DeriveSkyEffectDescriptors(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf, LightingDescriptors& a_out)
	{
		// The sky draws the pass itself, so the sky-object variant is no refusal here. A blend pair the alpha setup leaves as it finds it
		// keeps the sky's blend mode at the draw.
		const std::uint32_t variants = EffectVariantsOf(a_property, a_leaf);
		if (!(variants & kEffectVariantSkyObject) || (variants & ~kEffectVariantSkyObject) || ParticleGeometryType(a_leaf.Type()))
			return Ineligible::EffectVariant;
		EffectDraw draw;
		draw.blending = a_leaf.AlphaBlending();
		draw.blendMode = draw.blending ? AlphaBlendModeOf(*a_leaf.alpha) : 0u;
		WriteEffectDescriptors(EffectPassOf(a_property, a_leaf, false), a_property.flags, draw, a_out);
		return Ineligible::None;
	}
}
