// The height map of each material Extended Materials displaces: a material contributor that names its slot and channel, so the
// material's row gets the texture's height bounds (HeightBounds) and Lighting.hlsl traces through them.

#include "EnginePorts/Textures/HeightBounds.h"
#include "Features/DrawcallLimitFix/Integrations/ExtendedMaterials/ExtendedMaterials.h"
#include "SceneRenderer/Extensions/Materials.h"

#include "Features/ExtendedMaterials.h"
#include "Globals.h"
#include "ShaderCache.h"

#include <cstdint>
#include <string>

namespace DCLF::Integrations::ExtendedMaterials
{
	namespace
	{
		using Technique = SIE::ShaderCache::LightingShaderTechniques;

		constexpr std::uint32_t kTruePbr = static_cast<std::uint32_t>(SIE::ShaderCache::LightingShaderFlags::TruePbr);
		// Lighting.hlsl's slots, and the channel it takes the height from.
		constexpr std::uint32_t kParallaxSlot = 3, kDisplacementSlot = 4, kEnvironmentMaskSlot = 5;
		constexpr std::uint32_t kRed = 0, kAlpha = 3;

		// Whether bounds are built follows the settings in ExtendedMaterials::EarlyPrepass, so a record does not depend on them.
		void Sample(Api::MaterialContributorFrame& a_frame) { a_frame.SetActive(globals::features::extendedMaterials.loaded); }
		bool Covers(const Api::MaterialContributorEvaluation&) { return true; }

		Api::MaterialOutcome Evaluate(Api::MaterialContributorEvaluation& a_evaluation)
		{
			// Land blends several height maps, each traced without bounds.
			const auto technique = SIE::ShaderCache::GetLightingTechnique(a_evaluation.Pass());
			if (technique == Technique::MTLand || technique == Technique::MTLandLODBlend)
				return Api::MaterialOutcome::Made;
			if (a_evaluation.Pass() & kTruePbr) {
				a_evaluation.SetHeightSource(kDisplacementSlot, kRed);
				return Api::MaterialOutcome::Made;
			}
			// A material's feature has its technique's number.
			switch (static_cast<Technique>(a_evaluation.Feature())) {
			case Technique::Parallax:
			case Technique::ParallaxOcc:
				a_evaluation.SetHeightSource(kParallaxSlot, kRed);
				break;
			case Technique::Envmap:
			case Technique::MultilayerParallax:
			case Technique::Eye:
				// A complex material keeps its height in the mask's alpha.
				a_evaluation.SetHeightSource(kEnvironmentMaskSlot, kAlpha);
				break;
			default:
				break;
			}
			return Api::MaterialOutcome::Made;
		}

		void Lines(std::string& a_text)
		{
			if (globals::features::extendedMaterials.loaded)
				a_text += "[DCLF] parallax height bounds: " + DCLF::HeightBounds::Get().Describe() + "\n";
		}
	}

	void InstallParallaxHeights(Api::InstallContext& a_context)
	{
		a_context.RegisterMaterialContributor({ .name = "parallax heights",
			.stage = Api::MaterialStage::After,
			.order = 2,
			.signatureBits = kTruePbr,
			.sample = &Sample,
			.covers = &Covers,
			.evaluate = &Evaluate });
		a_context.RegisterReportLines({ .name = "parallax height bounds", .point = Api::ReportPoint::AsyncWork, .text = &Lines });
	}
}
