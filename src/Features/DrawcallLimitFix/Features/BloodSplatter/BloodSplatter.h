#pragma once

#include "RenderGraph/BufferRef.h"

// The engine's screen blood, drawn by an ORG pass at the EngineDraws anchor from ScreenSplatter's root and camera and a snapshot block. The
// engine's batch is not run. Programs are prebuilt at setup, so the first hit never waits.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawProgram.h"
#include "Snapshot/FrameSnapshot.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace DCLF::Features::BloodSplatter
{
	namespace Address
	{
		// LightLoc, the flare scale and the HDR target, from the world camera.
		inline constexpr Engine::Offset kFlareSetup{ { 106979 }, { 100269 } };
		// The point the flare setup aims at (AE 106384): the eye plus the sun's direction or the near lights' blend. AE 1.7.104 gave it a new id
		// (the call at +0x73).
		inline constexpr Engine::Offset kFlarePoint{ { 106384 }, { 99740 }, { 527758 } };
		// Written by the flare setup and ScreenSplatter::Update, read by SetupGeometry and SetupTechnique.
		inline constexpr Engine::Offset kFlareScale{ { 414855 }, { 527908 } };
		inline constexpr Engine::Offset kCtrl{ { 414856 }, { 527909 } };
		inline constexpr Engine::Offset kLightLoc{ { 414858 }, { 527911 } };
		inline constexpr Engine::Offset kFlareAlphaScale{ { 391123 }, { 513344 } };
		inline constexpr Engine::Offset kAlphaScale{ { 391124 }, { 513345 } };
		inline constexpr Engine::Offset kShader{ { 414854 }, { 527907 } };
	}

	/** @brief Must match BloodSplatterOrgDraw in BloodSplatter.hlsl. */
	struct DrawConstants
	{
		float worldViewProj[4][4];         // VS b2 c0-c3 (rows)
		float lightLoc[4];                 // VS b2 c4
		float ctrl[4];                     // VS b2 c5
		float alpha[4];                    // PS b2 c0
		std::uint32_t textures[4];         // t0-t3
		std::uint32_t samplers[4];         // s0-s3
		RenderGraph::BufferRef vertexRef;  // the vertex stage pulls vertices through this
		RenderGraph::BufferRef indexRef;
		std::uint32_t vertexLayout[2];
		std::uint32_t vertexStride;
		std::uint32_t firstIndex;
	};
	static_assert(sizeof(DrawConstants) == 176, "BloodSplatterOrgDraw's layout");

	struct Draw
	{
		Family::ProgramKey key;
		std::shared_ptr<const void> program;  // a RasterProgram
		std::uint32_t indexCount = 0;
		Family::Viewport viewport;
		DrawConstants constants{};
	};

	struct Run
	{
		std::vector<Draw> draws;
		Family::Owners owners;
	};

	struct DrawInputs
	{
		bool flare = false;
		const Family::TriShape* shape = nullptr;
		std::uint32_t triangles = 0;
		float worldViewProj[4][4]{};
		float lightLoc[4]{};
		float ctrl = 0.0f;
		float alpha = 0.0f;
		float alphaBeforeFlare = 0.0f;                     // before the flare scale, which the render side takes from its camera
		std::array<ID3D11ShaderResourceView*, 4> views{};  // unwrapped; null where the technique samples nothing
		bool operator==(const DrawInputs&) const = default;
	};

	/**
	 * @brief The game's inputs (Snapshot::BlockId::ScreenBlood). The light flare setup computes the first two from the world camera and the sun,
	 * and ScreenSplatter::Update writes the others. The geometries are held, so the render side never walks the live root.
	 */
	struct Block
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::ScreenBlood;
		std::array<float, 4> lightLoc{};  // VS LightLoc: the light's screen position, 0.1 in w
		float flareScale = 0.0f;          // how much the camera faces the light: the flare's alpha factor
		float ctrl = 0.0f;                // VS Ctrl: fBloodSplatterFlareOffsetScale
		float alphaScale = 0.0f;
		float flareAlphaScale = 0.0f;
		// The world point the flare setup aimed at, when it found one.
		std::array<float, 3> flarePoint{};
		bool hasFlarePoint = false;
		std::vector<DrawInputs> draws;                // RenderBatches' order: the flares, then the splatters
		std::vector<Snapshot::EngineRef> geometries;
		std::string refused;  // why the draws could not be taken
		bool operator==(const Block&) const = default;
	};

	/** @brief Game thread, world snapshots. */
	void CaptureBlock(Snapshot::Builder& a_builder);

	/**
	 * @brief The draws Main::RenderScreenSplatter would make from the adopted snapshot, in RenderBatches' order. False, with a_why, when the
	 * capture could not take them. The flare's screen position and scale come from the drawn camera. Render thread.
	 */
	bool CollectDraws(std::vector<DrawInputs>& a_out, std::string& a_why);

	Api::Feature Feature();

	void InstallHooks();
	void PreflightHooks();

	// Render thread, except Setup.
	namespace BloodSplatterDraws
	{
		/** @brief Main thread, at CS's setup. */
		void Setup();
		/** @brief False is a tap error. */
		bool CanTake();
		/** @brief Null with a_building set while the program is still building. */
		std::shared_ptr<const void> Program(const Family::ProgramKey& a_key, bool* a_building);
		/** @brief Keeps a refused draw's imports and leases as long as a run's. */
		void Keep(Family::Owners&& a_owners);
		/** @brief False means the draws were not drawn. Logged. */
		bool Submit(std::shared_ptr<Run> a_run);
		/** @brief How the client reads a published target (the flare's adapted luminance). */
		Family::InputResult ReadPublished(std::string_view a_id, std::uint32_t& a_index);
		std::string Status();
	}
}
