#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Views.h"
#include "Snapshot/ShadowCameras.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace RE
{
	class NiCamera;
	class TESWaterReflections;
}

namespace RenderGraph::Engine::Native::WaterEffects
{
	struct Face;
}

namespace DCLF::Features::Reflection::ReflectionFaces
{
	/*
	 * The water reflection's cube map faces (addresses are AE 1.6.1170's). TESWaterReflections::Update (AE 32160) adds the cube camera's roots
	 * and calls its face render, whose place CS takes: the water update records the faces in the game half and DrawRecorded draws them.
	 */

	void Install();
	/** @brief Before any hook is written. */
	void Preflight();

	/** @brief a_drawn: the face's sky was drawn or cleared, so its LOD is to follow. Without it the face keeps its last picture. Render thread. */
	using FaceOriented = void (*)(const ShadowCameras::Camera& a_camera, std::uint32_t a_face, bool a_drawn);
	void SetFaceOriented(FaceOriented a_callback);

	/** @brief For a reflection CS owns, which no hooked call runs. */
	void UpdateReflection(RE::TESWaterReflections* a_reflection);

	/** @brief The roots an update adds, by bReflectLODLand, bReflectLODObjects and bReflectLODTrees. None with flag bit 12 or without LOD. */
	enum LodRoots : std::uint32_t
	{
		kReflectLand = 1u << 0,
		kReflectObjects = 1u << 1,
		kReflectTrees = 1u << 2,
		kReflectAll = kReflectLand | kReflectObjects | kReflectTrees,
	};
	/** @brief The running or last update's. Game thread. */
	std::uint32_t UpdateLodRoots();
	/** @brief The face being drawn's (kReflectAll before the first). Render thread. */
	std::uint32_t FaceLodRoots();

	/** @brief The sky's lower colour times the inverse frame buffer range, alpha 0, as TESWaterReflections::Update clears. */
	std::array<float, 4> FaceClearColour();

	/** @brief The cube camera's (BSCubeMapCamera +0x188), after an update's last face as the engine's face render does. */
	void ReleaseRoots(RE::NiCamera* a_camera);

	/** @brief A bit per face. One in neither mask was not drawn this time. */
	struct DrawnFaces
	{
		std::uint32_t drawn = 0;
		std::uint32_t refused = 0;  // CS never draws a face like it
	};

	/** @brief Draws each face with its sky and LOD, or with its LOD on the clear colour while bReflectSky is off. Render thread. */
	DrawnFaces DrawRecorded(std::span<const ::RenderGraph::Engine::Native::WaterEffects::Face> a_faces);

	/** @brief Since the last call. */
	std::string TakeReport();

	/** @brief Values match Api::ViewRootBit. */
	enum RootBits : std::uint32_t
	{
		kLodRoots = Api::ViewRootBit(Api::ViewRoot::LodLandAndObjects),
		kTreeRoot = Api::ViewRootBit(Api::ViewRoot::LodTrees),
	};
	/** @brief RootBits: those DCLF can draw now, those that only wait for pipelines, and those whose pipelines failed. */
	struct RootStates
	{
		std::uint32_t owned = 0, waiting = 0, failed = 0;
	};
	using RootStatesOf = RootStates (*)();
	void SetRootStates(RootStatesOf a_callback);
}
