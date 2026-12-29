// Physical Sky: its pixel-stage resources as frame textures, and as the engine draw families' handles. The render thread's
// callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/PhysicalSky/PhysicalSky.h"
#include "Features/DrawcallLimitFix/Integrations/PhysicalSky/StormReplacement.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Globals.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/PhysicalSky.h"
#include "Features/PhysicalSky/PhysicalSkyPasses.h"
#include "Features/PhysicalSky/VolumetricCloudsPasses.h"
#include "Features/ViewAtmosphere/ViewAtmospherePasses.h"
#include "Features/ViewAtmosphere/ViewAtmosphereReflection.h"
#include "RenderGraph/PublishedResources.h"

#include <Render/Runtime/NullViews.h>

#include <format>

namespace DCLF::Integrations::PhysicalSky
{
	namespace
	{
		using PhysSkyKind = GpuTextures::ViewKind;

		/** @brief A register's published texture, and whether it is one of the clouds' outputs. */
		struct PhysSkySlot
		{
			std::string_view id;
			bool cloud = false;
		};

		// kLatchedTextureRegisters' textures, in that order. The two cloud targets of the main view are the filtered ones.
		constexpr std::array<PhysSkySlot, kLatchedTextureRegisters.size()> kPhysSkySlots{ {
			{ PhysicalSkyPasses::kTransmittanceLutId },
			{ PhysicalSkyPasses::kSkyViewLutId },
			{ PhysicalSkyPasses::kApLutId },
			{ PhysicalSkyPasses::kApShadowId },
			{ PhysicalSkyPasses::kSkyTailId },
			{ VolumetricCloudsPasses::kVolCubeDepthId, true },
			{ VolumetricCloudsPasses::kCloudShadowMeanId, true },
			{ PhysicalSkyPasses::kDiskPhaseLutId },
			{ VolumetricCloudsPasses::kLightningReflectionId, true },
			{ VolumetricCloudsPasses::kVolTrId, true },
			{ VolumetricCloudsPasses::kVolLumId, true },
			{ VolumetricCloudsPasses::kShadowVolumeId, true },
			{ VolumetricCloudsPasses::kLightningChannelsId, true },
			{ VolumetricCloudsPasses::kVolCubeTrId, true },
			{ VolumetricCloudsPasses::kVolCubeLumId, true },
		} };

		// The id a draw reads for a slot now, empty for a zero view of its kind. The clouds' outputs hold nothing before the cloud
		// client's first run writes them.
		std::string_view PhysSkyIdOf(const PhysSkySlot& a_slot)
		{
			const auto& sky = globals::features::physicalSky;
			if (!sky.loaded || !sky.cbData.enabled || (a_slot.cloud && !VolumetricCloudsPasses::OutputsWritten()))
				return {};
			return a_slot.id;
		}

		constexpr std::size_t PhysSkySlotOf(std::uint32_t a_register)
		{
			for (std::size_t i = 0; i < kLatchedTextureRegisters.size(); ++i)
				if (kLatchedTextureRegisters[i] == a_register)
					return i;
			return kLatchedTextureRegisters.size();
		}

		template <std::uint32_t Register>
		std::string_view PhysSkyFrameId()
		{
			return PhysSkyIdOf(kPhysSkySlots[PhysSkySlotOf(Register)]);
		}

		/** @brief What a frame texture reads while its id is empty or not published. */
		template <PhysSkyKind Kind>
		void* PhysSkyNullView()
		{
			return GpuTextures::NullView(Kind);
		}

		constexpr org::runtime::NullViewKind NullKindOf(PhysSkyKind a_kind)
		{
			return a_kind == PhysSkyKind::Texture3D ? org::runtime::NullViewKind::Texture3D :
			       a_kind == PhysSkyKind::Cube      ? org::runtime::NullViewKind::TextureCube :
			                                          org::runtime::NullViewKind::Texture2D;
		}

		// The view medium's cloud depth: the clouds' filtered depth target.
		std::string_view PhysSkyMediumCloudDepthId()
		{
			const auto& sky = globals::features::physicalSky;
			return sky.IsActive() && sky.VolumetricCloudsEnabled() && VolumetricCloudsPasses::OutputsWritten() ? VolumetricCloudsPasses::kVolAuxId : std::string_view{};
		}

		std::string_view PhysSkyDirLightTransmittanceId()
		{
			const auto& sky = globals::features::physicalSky;
			return sky.loaded && sky.cbData.enabled ? PhysicalSkyPasses::kDirLightTransmittanceId : std::string_view{};
		}

		template <std::uint32_t Register>
		void RegisterPhysSkySlot(Api::InstallContext& a_context, std::string_view a_name)
		{
			constexpr std::size_t slot = PhysSkySlotOf(Register);
			static_assert(slot < kLatchedTextureRegisters.size());
			a_context.RegisterFrameTexture(
				{ .name = a_name, .textureRegister = Register, .view = &PhysSkyNullView<kLatchedTextureKinds[slot]>, .graphResources = { kPhysSkySlots[slot].id }, .graphId = &PhysSkyFrameId<Register>, .declared = NullKindOf(kLatchedTextureKinds[slot]) });
		}

		// Commits read the LUTs ordered after the LUT passes at EarlyPrepass.
		void Install(Api::InstallContext& a_context)
		{
			RegisterPhysSkySlot<kTransmittanceRegister>(a_context, "physical sky transmittance");
			RegisterPhysSkySlot<kSkyViewRegister>(a_context, "physical sky sky-view");
			RegisterPhysSkySlot<kAerialPerspectiveRegister>(a_context, "physical sky aerial perspective");
			RegisterPhysSkySlot<kApShadowRegister>(a_context, "physical sky aerial perspective shadow");
			RegisterPhysSkySlot<kSkyTailRegister>(a_context, "physical sky sky tail");
			RegisterPhysSkySlot<kVolCubeDepthRegister>(a_context, "physical sky cloud cube depth");
			RegisterPhysSkySlot<kShadowMeanRegister>(a_context, "physical sky cloud shadow mean");
			RegisterPhysSkySlot<kDiskPhaseRegister>(a_context, "physical sky disk phase");
			RegisterPhysSkySlot<kLightningReflectionRegister>(a_context, "physical sky lightning reflection");
			RegisterPhysSkySlot<kVolTrRegister>(a_context, "physical sky cloud transmittance");
			RegisterPhysSkySlot<kVolLumRegister>(a_context, "physical sky cloud luminance");
			RegisterPhysSkySlot<kShadowVolumeRegister>(a_context, "physical sky cloud shadow volume");
			RegisterPhysSkySlot<kLightningChannelsRegister>(a_context, "physical sky lightning channels");
			RegisterPhysSkySlot<kVolCubeTrRegister>(a_context, "physical sky cloud cube transmittance");
			RegisterPhysSkySlot<kVolCubeLumRegister>(a_context, "physical sky cloud cube luminance");
			a_context.RegisterFrameTexture({ .name = "physical sky sun transmittance",
				.textureRegister = kDirLightTransmittanceRegister,
				.view = &PhysSkyNullView<PhysSkyKind::Texture2D>,
				.graphResources = { PhysicalSkyPasses::kDirLightTransmittanceId },
				.graphId = &PhysSkyDirLightTransmittanceId });
			a_context.RegisterFrameTexture({ .name = "physical sky medium cloud depth",
				.textureRegister = kMediumCloudDepthRegister,
				.view = &PhysSkyNullView<PhysSkyKind::Texture2D>,
				.graphResources = { VolumetricCloudsPasses::kVolAuxId },
				.graphId = &PhysSkyMediumCloudDepthId });
			StormReplacement::Register(a_context);
		}
	}

	std::vector<std::string> LatchedMediumIds(bool a_faces)
	{
		if (a_faces)
			return { std::string(ViewAtmosphereReflection::kLuminanceId), std::string(ViewAtmosphereReflection::kTransmittanceId),
				std::string(ViewAtmosphereReflection::kParametersId) };
		return { std::string(ViewAtmospherePasses::kLuminanceId), std::string(ViewAtmospherePasses::kTransmittanceId), std::string(ViewAtmospherePasses::kParametersId) };
	}

	namespace
	{
		/**
		 * @brief The medium's handles, as DCLF's frame textures at t104, t107 and t108 pick them: the main medium while it is published,
		 * the reflection medium (published at setup, its parameters saying no medium on runs it does not run) for the faces, else null
		 * views, which read as no medium.
		 */
		bool ResolveMedium(LatchedHandles& a_out, std::vector<std::shared_ptr<const void>>& a_owners, const ReadPublished& a_read, std::string& a_why, bool a_faces)
		{
			const bool published = a_faces ? PublishedResources::IsPublished(ViewAtmosphereReflection::kParametersId) : ViewAtmospherePasses::Get().MediumPublished();
			if (published) {
				const std::array<std::string_view, 3> main{ ViewAtmospherePasses::kLuminanceId, ViewAtmospherePasses::kTransmittanceId, ViewAtmospherePasses::kParametersId };
				const std::array<std::string_view, 3> faces{ ViewAtmosphereReflection::kLuminanceId, ViewAtmosphereReflection::kTransmittanceId,
					ViewAtmosphereReflection::kParametersId };
				const auto& ids = a_faces ? faces : main;
				for (std::size_t i = 0; i < ids.size(); ++i) {
					std::string why;
					if (!a_read(ids[i], a_out.medium[i], why)) {
						a_why = std::format("Atmosphere and Fog's '{}': {}", ids[i], why);
						return false;
					}
				}
				return true;
			}
			const std::array<GpuTextures::ViewKind, 3> kinds{ GpuTextures::ViewKind::Texture3D, GpuTextures::ViewKind::Texture3D, GpuTextures::ViewKind::Buffer };
			for (std::size_t i = 0; i < kinds.size(); ++i) {
				auto binding = GpuTextures::Get().NullOf(kinds[i]);
				if (binding.index == GpuTextures::kInvalid) {
					a_why = "Atmosphere and Fog's medium has no null view";
					return false;
				}
				a_out.medium[i] = binding.index;
				if (binding.owner)
					a_owners.push_back(std::move(binding.owner));
			}
			return true;
		}

		/** @brief A register's handle: a_id while it is published, else the null view of a_kind. */
		bool ResolveTexture(std::string_view a_id, PhysSkyKind a_kind, std::uint32_t a_register, std::uint32_t& a_out, std::vector<std::shared_ptr<const void>>& a_owners,
			const ReadPublished& a_read, std::string& a_why)
		{
			if (!a_id.empty() && PublishedResources::IsPublished(a_id)) {
				std::string why;
				if (a_read(a_id, a_out, why))
					return true;
				a_why = std::format("Physical Sky's t{} holds '{}': {}", a_register, a_id, why);
				return false;
			}
			auto binding = GpuTextures::Get().NullOf(a_kind);
			if (binding.index == GpuTextures::kInvalid) {
				a_why = std::format("Physical Sky's t{} has no null view", a_register);
				return false;
			}
			a_out = binding.index;
			if (binding.owner)
				a_owners.push_back(std::move(binding.owner));
			return true;
		}
	}

	bool ResolveLatchedHandles(LatchedHandles& a_out, std::vector<std::shared_ptr<const void>>& a_owners, const ReadPublished& a_read, std::string& a_why, bool a_faces,
		bool a_cloudDepth)
	{
		a_out = {};
		// The medium is Atmosphere and Fog's, which height fog alone can run, so it is resolved without Physical Sky too.
		if (!ResolveMedium(a_out, a_owners, a_read, a_why, a_faces))
			return false;
		if (!globals::features::physicalSky.loaded)
			return true;
		if (a_cloudDepth &&
			!ResolveTexture(PhysSkyMediumCloudDepthId(), PhysSkyKind::Texture2D, kMediumCloudDepthRegister, a_out.medium[3], a_owners, a_read, a_why))
			return false;
		for (std::size_t i = 0; i < kLatchedTextureRegisters.size(); ++i)
			if (!ResolveTexture(PhysSkyIdOf(kPhysSkySlots[i]), kLatchedTextureKinds[i], kLatchedTextureRegisters[i], a_out.textures[i], a_owners, a_read, a_why))
				return false;
		const auto& graph = PhysicalSkyPasses::Get();
		for (const auto [at, which] : { std::pair{ 0, PhysicalSkyPasses::Sampler::Transmittance }, std::pair{ 1, PhysicalSkyPasses::Sampler::SkyView } }) {
			std::shared_ptr<const void> owner;
			a_out.samplers[at] = graph.SamplerIndex(which, &owner);
			if (a_out.samplers[at] == PhysicalSkyPasses::kNoSampler) {
				a_why = "Physical Sky's samplers were not made";
				return false;
			}
			a_owners.push_back(std::move(owner));
		}
		return true;
	}

	Api::Feature Integration()
	{
		return { .name = "physical sky", .install = &Install, .status = [] { return FeatureStatus(globals::features::physicalSky); } };
	}
}
