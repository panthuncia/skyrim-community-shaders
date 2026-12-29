// Extended Translucency's SetupGeometry hook puts a blended geometry's material model in the permutation. Here the model comes from the
// AnisotropicAlphaMaterial extra in the geometry's record and goes into the Lighting key's spare bits, so each has its own pipeline.

#include "Features/DrawcallLimitFix/Integrations/IntegrationList.h"
#include "SceneRenderer/Extensions/ClassifyInputs.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"

#include "Features/ExtendedTranslucency.h"

#include <cstdint>

namespace DCLF::Integrations::ExtendedTranslucency
{
	namespace
	{
		using Model = ::ExtendedTranslucency::MaterialModel;

		// The Lighting key values below are free for other claimants.
		constexpr std::uint32_t kFirstKeyValue = 3;

		// Set at install, before any join.
		Api::GeometryExtraId materialExtra;
		// "Skinned Mesh Only". A key keeps the answer of its join, so a change has to make every object join again.
		Api::ClassifyInputId skinnedOnly;

		std::uint32_t TranslucencyModelOf(const Api::LightingJoinView& a_view)
		{
			const auto& leaf = a_view.leaf;
			const auto* alpha = leaf.alpha && leaf.alpha->rtti == globals::rtti::NiAlphaPropertyRTTI.get() ? leaf.alpha : nullptr;
			const auto* light = leaf.property && leaf.property->rtti == globals::rtti::BSLightingShaderPropertyRTTI.get() ? leaf.property : nullptr;
			if (!(light && light->alpha < 0.999f) && (!alpha || !(alpha->flags & 1u)))
				return Model::DescriptorDisabled;
			const auto value = a_view.Extra(materialExtra);
			if (value == SceneCapture::GeometryRecord::kNoExtra)
				return !Extensions::ClassifyInputOn(skinnedOnly) || a_view.Skinned() ? Model::DescriptorUseDefault : Model::DescriptorDisabled;
			if (value == SceneCapture::GeometryRecord::kWrongExtra)
				return Model::DescriptorDisabled;
			const auto material = static_cast<std::uint32_t>(value) & ::ExtendedTranslucency::ExtraFeatureDescriptorMask;
			return material == Model::Disabled ? Model::DescriptorDisabled : material;
		}

		// The model XOR DescriptorDisabled, or 0. The shader reads every descriptor from 5 up as disabled, so those models need no value
		// and the ones below kFirstKeyValue stay free.
		std::uint32_t KeyBits(const Api::LightingJoinView& a_view)
		{
			const auto bits = globals::features::extendedTranslucency.loaded ? (Model::DescriptorDisabled ^ TranslucencyModelOf(a_view)) & 7u : 0u;
			return bits >= kFirstKeyValue ? bits : 0u;
		}

		// As the shader's ExtraFeatureDescriptor holds the model.
		std::uint32_t Permutation(std::uint32_t a_keyBits)
		{
			return globals::features::extendedTranslucency.loaded ?
			           (a_keyBits >= kFirstKeyValue ? Model::DescriptorDisabled ^ a_keyBits : Model::DescriptorDisabled) << ::ExtendedTranslucency::ExtraFeatureDescriptorShift :
			           0u;
		}

		void Install(Api::InstallContext& a_context)
		{
			materialExtra = a_context.DeclareGeometryExtra("AnisotropicAlphaMaterial");
			skinnedOnly = a_context.RegisterClassifyInput({ .name = "extended translucency skinned only", .sample = [] { return globals::features::extendedTranslucency.settings.SkinnedOnly; } });
			a_context.RegisterLightingKeyBits({ .keyBits = &KeyBits, .permutation = &Permutation });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "extended translucency", .install = &Install, .status = [] { return FeatureStatus(globals::features::extendedTranslucency); } };
	}
}
