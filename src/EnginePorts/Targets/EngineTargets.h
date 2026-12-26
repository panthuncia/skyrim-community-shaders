#pragma once

#include <d3d11.h>

#include <cstdint>
#include <optional>
#include <span>

#include "RenderGraph/FrameAnchors.h"

namespace RenderGraph::Frame::MemoryDemand
{
	enum class Use : std::uint8_t;
}

/**
* @brief The engine's side of the engine target set (EngineTargetSet.h): the four create detours and native resizes.
*
* The engine makes its set once, with D3D11 before the graph exists. Engine::Setup then declares every target (DeclareSet), and
* the fields get tripwire handles over the declared textures for the session. The engine making a colour, depth or cube target
* after that is fatal: its own resize never runs, and Resize does its work. Resize raises the shapes, and the revision that carries
* them points the handles at the new versions at its adoption.
*/
namespace RenderGraph::Engine::Targets
{
	void Install();

	/** @brief Call after BSShaderRenderTargets::Create, before DeclareSet: raises Vars::DisplaySize() and the shape variables features read. */
	void OnEngineSet();

	/**
	* @brief Whether DeclareSet is running the engine's set to check native resize sizes (Resize). The create detours then only note
	* each size, and BSShaderRenderTargets::Create's hook only calls the engine's function. Main thread.
	*/
	bool Probing();

	/**
	* @brief Native, a window resize to a_width x a_height: the set's part of the engine's resize, without the engine's set. Every
	* target takes the size BSShaderRenderTargets::Create gives it at that screen (checked against the engine at DeclareSet), the
	* shape variables are raised so the next revision makes the new versions, and the engine gets the level count of its camera depth
	* now. False, doing nothing, outside native or at the size the set already has. Render owner. Fatal on any failure.
	*/
	bool Resize(std::uint32_t a_width, std::uint32_t a_height);

	/**
	* @brief Puts tripwire handles in the fields, at DeclareSet's end. Fills Identify's map. Once; later calls do nothing.
	*/
	void InstallHandles();

	/** @brief Fatal when a colour target's field no longer holds the set's handle (a feature wrote it). Render thread. */
	void CheckFields(std::string_view a_where);

	/** @brief A target that is one texel until something wants its memory (MemoryDemand), at the shape it has then. */
	struct DemandTarget
	{
		Frame::MemoryDemand::Use use;
		D3D11_TEXTURE2D_DESC desc;
	};

	/** @brief The demand target a texture handle in an engine field stands for, or nothing for any other texture. Any thread. */
	std::optional<DemandTarget> DemandTargetOf(const ID3D11Resource* a_texture);

	/** @brief How a CS feature changes an engine target's shape. Only read by the target's declaration. */
	struct Plan
	{
		const char* owner = "?";                   // for the log
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;  // UNKNOWN keeps the engine's
		UINT bindFlags = 0;                        // 0 keeps the engine's
		bool mainSize = false;                     // kMAIN's size instead of the engine's own
		bool dropCopy = false;                     // otherwise the copy keeps the engine's format, as HDR leaves it
	};

	/** @brief Call before Engine::Setup (DeclareSet). A later call for the same target replaces the plan; one after DeclareSet is fatal. */
	void PlanTarget(std::uint32_t a_target, const Plan& a_plan);

	/** @brief Whether compute passes will store to targets of these formats, asked once with the declared formats. */
	using StorageCheck = bool (*)(std::span<const DXGI_FORMAT> a_formats);
	/**
	 * @brief Call before Engine::Setup, as PlanTarget. DeclareSet asks a_check, on the native device, and makes all of a_targets with
	 * unordered access when it says yes.
	 */
	void PlanStorage(std::span<const std::uint32_t> a_targets, StorageCheck a_check);
}
