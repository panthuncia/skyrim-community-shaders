#pragma once

#include "EnginePorts/ImageSpace/ImageSpace.h"
#include "Snapshot/FrameSnapshot.h"
#include "Snapshot/Retire.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <winrt/base.h>

struct ID3D11ShaderResourceView;
struct ID3D11Texture2D;

/**
* @brief The face tint bakes, split into a game half and a render half.
*
* The engine queues a job when an actor's head needs a tint texture. Its FaceGen::UpdatePending (SE 26455, AE 27041) draws each job's
* sixteen masks with ISAlphaBlend into kPLAYER_FACEGEN_TINT and copies that into a new texture for the head. Its two calls are gone:
* - Game half, in the capture: each queued job becomes a Bake and is freed as the engine frees it. A bake fills the texture the head has,
*   because Drawcall Limit Fix keeps the view a face material named when it was captured. It stays in the block until the render side
*   reports it done, so a dropped snapshot loses no bake.
* - Render half, at each world frame's start: one bake at a time is drawn as the face tint step (ImageSpace::StageFaceTint). The next
*   world frame, once the step's stage was submitted, copies the target into the head's texture and reports it done.
*/
namespace Snapshot::FaceTint
{
	/** @brief The engine's name for the texture it points the player's face material at on a race menu tint change. */
	inline constexpr const char* kPlayerFaceTint = "Player face tint";

	/** @brief Main thread, with the face tint textures a batch of bakes replaced. The scene renderer's material writes set it at static initialisation. */
	inline void (*tintsReplaced)(std::vector<RE::NiPointer<RE::NiSourceTexture>> a_heads) = nullptr;

	/** @brief Made and let go on the main thread. The render side reads it through the adopted snapshot. */
	struct Bake
	{
		Bake() = default;
		Bake(const Bake&) = delete;
		Bake& operator=(const Bake&) = delete;
		~Bake();

		std::uint64_t serial = 0;
		std::array<EngineRef, 16> masks;                    // NiSourceTextures, kept alive with their views
		std::array<ID3D11ShaderResourceView*, 16> views{};  // unwrapped, null for an unset or depth slot
		RenderGraph::Engine::ImageSpace::StepRows rows;     // ISAlphaBlend's pixel rows from the job's param
		EngineRef head;                                     // the NiSourceTexture that keeps its texture alive
		// The same texture for a race menu's bake of the player's face, whose material is captured again when done.
		RE::NiPointer<RE::NiSourceTexture> playerFace;  // holder: FaceTint.PlayerTexture
		// The result and kPLAYER_FACEGEN_TINT's texture (unwrapped). Each holds a reference, since the render side copies between them a frame or
		// more after the capture, and a released handle can name another texture by then.
		winrt::com_ptr<ID3D11Texture2D> destination;
		winrt::com_ptr<ID3D11Texture2D> source;
	};

	struct Block
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::FaceTint;
		std::vector<std::shared_ptr<const Bake>> bakes;  // serial order, not yet reported done
		bool operator==(const Block& a_other) const
		{
			return bakes.size() == a_other.bakes.size() && (bakes.empty() || (bakes.front() == a_other.bakes.front() && bakes.back() == a_other.bakes.back()));
		}
	};

	/** @brief Removes the engine's two UpdatePending calls and registers the capture. */
	void InstallHooks();

	/** @brief Render owner, at each Renderer::Begin after the engine's. World frames only. */
	void RenderFrame();

	/** @brief The counters since the last call. Empty before the hooks are in. */
	std::string TakeStatsLine();

	/**
	* @brief Game thread. The last bakes with their layers, and the tint texture each face reads (a capture's end/face-tints.tsv). Of two rows
	* naming one target, the later one drew last.
	*/
	std::string Text();
}
