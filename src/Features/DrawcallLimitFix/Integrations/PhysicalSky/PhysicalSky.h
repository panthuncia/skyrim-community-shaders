#pragma once

// Physical Sky's pixel-stage resources.
// - DCLF's draws read them as frame textures. So the reflection's faces, drawn before the main pass, read them too.
// - The engine draw families (sky, water) latch their heap indices per draw (LatchedHandles, Common/PhysicalSkyOrgHandles.hlsli).
// While the sky does not render, or the clouds have written nothing yet, a draw reads a zero view of the declared kind. Zero is no
// contribution to every reader but the clouds': there it is zero transmittance, so BeginFrame (PhysicalSkyPasses) keeps
// enableVolumetricClouds off until they are written.

#include "SceneRenderer/Api/Feature.h"
#include "EnginePorts/Textures/GpuTextures.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DCLF::Integrations::PhysicalSky
{
	inline constexpr std::uint32_t kTransmittanceRegister = 61;
	inline constexpr std::uint32_t kSkyViewRegister = 62;
	inline constexpr std::uint32_t kAerialPerspectiveRegister = 63;
	inline constexpr std::uint32_t kApShadowRegister = 64;
	inline constexpr std::uint32_t kSkyTailRegister = 66;
	inline constexpr std::uint32_t kVolCubeDepthRegister = 67;
	inline constexpr std::uint32_t kShadowMeanRegister = 69;
	inline constexpr std::uint32_t kDiskPhaseRegister = 106;
	inline constexpr std::uint32_t kLightningReflectionRegister = 109;
	inline constexpr std::uint32_t kVolTrRegister = 110;
	inline constexpr std::uint32_t kVolLumRegister = 111;
	inline constexpr std::uint32_t kShadowVolumeRegister = 112;
	inline constexpr std::uint32_t kLightningChannelsRegister = 113;
	inline constexpr std::uint32_t kVolCubeTrRegister = 114;
	inline constexpr std::uint32_t kVolCubeLumRegister = 115;
	// The sun's transmittance at the camera, which only the object and grass shaders read (PHYSSKY_CACHED_DIRLIGHT_TR).
	inline constexpr std::uint32_t kDirLightTransmittanceRegister = 54;
	// The view medium's cloud depth (Common/ViewMedium.hlsli). t116 is DCLF's pixel object rows.
	inline constexpr std::uint32_t kMediumCloudDepthRegister = 105;

	/** @brief The registers the engine draw families latch, in Common/PhysicalSkyOrgHandles.hlsli's order. */
	inline constexpr std::array<std::uint32_t, 15> kLatchedTextureRegisters{ kTransmittanceRegister, kSkyViewRegister, kAerialPerspectiveRegister,
		kApShadowRegister, kSkyTailRegister, kVolCubeDepthRegister, kShadowMeanRegister, kDiskPhaseRegister, kLightningReflectionRegister, kVolTrRegister,
		kVolLumRegister, kShadowVolumeRegister, kLightningChannelsRegister, kVolCubeTrRegister, kVolCubeLumRegister };

	/** @brief Each register's kind, as Physical Sky's header declares it. */
	inline constexpr std::array<GpuTextures::ViewKind, kLatchedTextureRegisters.size()> kLatchedTextureKinds{ GpuTextures::ViewKind::Texture2D,
		GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Texture3D, GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Texture2D,
		GpuTextures::ViewKind::Cube, GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Cube,
		GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Texture3D, GpuTextures::ViewKind::Texture2D,
		GpuTextures::ViewKind::Cube, GpuTextures::ViewKind::Cube };

	/**
	 * @brief PhysSkyOrgHandles (Common/PhysicalSkyOrgHandles.hlsli): the textures' heap indices, SampTr and SampSv, then Atmosphere and
	 * Fog's medium (luminance, transmittance, parameters). Physical Sky's header asks the medium whether it replaces the aerial
	 * perspective and the AP shadow, so a draw that reads Physical Sky needs it too.
	 */
	struct LatchedHandles
	{
		std::array<std::uint32_t, 16> textures{};
		std::array<std::uint32_t, 4> samplers{};
		std::array<std::uint32_t, 4> medium{};
		bool operator==(const LatchedHandles&) const = default;
	};
	static_assert(sizeof(LatchedHandles) == 96, "PhysSkyOrgHandles' layout");

	/** @brief The medium ids an engine draw family's client lists: the main view's, or with a_faces the reflection faces'. */
	std::vector<std::string> LatchedMediumIds(bool a_faces = false);

	/** @brief How an engine draw family reads a published id: false when its client cannot, with a_why set. */
	using ReadPublished = std::function<bool(std::string_view a_id, std::uint32_t& a_index, std::string& a_why)>;

	/**
	 * @brief Render thread, per batch. An engine draw family's handles: each published texture by a_read, a null view for any
	 * other, and PhysicalSkyPasses' samplers. Those stay zero while Physical Sky is not loaded, since no shader then declares them.
	 * The medium is the main view's, or with a_faces the reflection faces'; null views (no medium) while it is not published.
	 * With a_cloudDepth, medium[3] is the view medium's cloud depth (t105), which only the water family reads.
	 * False with a_why when one cannot be read. The batch then cannot be drawn.
	 */
	bool ResolveLatchedHandles(LatchedHandles& a_out, std::vector<std::shared_ptr<const void>>& a_owners, const ReadPublished& a_read, std::string& a_why,
		bool a_faces = false, bool a_cloudDepth = false);

	Api::Feature Integration();
}
