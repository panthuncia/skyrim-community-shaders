#pragma once

// Physical Sky's pixel-stage resources. DCLF's draws read them as frame textures, and the engine draw families (sky, water) latch their
// heap indices per draw. While the sky does not render, or the clouds have written nothing yet, a draw reads a zero view. Zero adds nothing
// for any reader but the clouds', where it is zero transmittance, so PhysicalSkyPasses::BeginFrame keeps enableVolumetricClouds off until
// they are written.

#include "EnginePorts/Textures/GpuTextures.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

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

	// As Physical Sky's header declares each register.
	inline constexpr std::array<GpuTextures::ViewKind, kLatchedTextureRegisters.size()> kLatchedTextureKinds{ GpuTextures::ViewKind::Texture2D,
		GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Texture3D, GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Texture2D,
		GpuTextures::ViewKind::Cube, GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Cube,
		GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Texture2D, GpuTextures::ViewKind::Texture3D, GpuTextures::ViewKind::Texture2D,
		GpuTextures::ViewKind::Cube, GpuTextures::ViewKind::Cube };

	/**
	 * @brief PhysSkyOrgHandles (Common/PhysicalSkyOrgHandles.hlsli): the textures, SampTr and SampSv, then Atmosphere and Fog's medium
	 * (luminance, transmittance, parameters), which can replace the aerial perspective and the AP shadow.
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
	 * @brief Render thread, per batch. A texture that is not published gets a null view. While Physical Sky is not loaded its handles stay
	 * zero, since no shader declares them then. The medium is the main view's, or with a_faces the reflection faces'. With a_cloudDepth,
	 * medium[3] is the view medium's cloud depth (t105). False with a_why when a handle cannot be read: the batch can't be drawn.
	 */
	bool ResolveLatchedHandles(LatchedHandles& a_out, std::vector<std::shared_ptr<const void>>& a_owners, const ReadPublished& a_read, std::string& a_why,
		bool a_faces = false, bool a_cloudDepth = false);

	Api::Feature Integration();
}
