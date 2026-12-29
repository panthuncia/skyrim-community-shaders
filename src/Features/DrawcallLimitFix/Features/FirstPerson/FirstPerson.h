#pragma once

// DCLF draws the player's first-person skeleton as a view of the one scene (dclf-architecture.md, "First person as a view bit"), in two
// epochs: one at the depth commit and one at the colour render. Core keeps what every bucketed view shares, keyed by the view's slot.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace DCLF::Features::FirstPerson
{
	// Set at install.
	inline Api::ViewSetId gView;

	// BuildDrawsCS.hlsl mirrors kViewFirstPerson (Features/Manifest.cpp), checked at install.
	inline constexpr std::uint8_t kSetFirstPerson = 1u << 6;
	inline constexpr std::uint32_t kViewFirstPerson = 1u << 11;
	// Above Core's ForwardPipelineKey bits. Its value is part of the keys' recipe ids.
	inline constexpr std::uint32_t kForwardKeyFirstPerson = 4;

	Api::Feature Feature();

	/** @brief The game half's frame start: the latch and the skeleton's walk. */
	void BeginGameFrame(const Api::ViewPointContext& a_context);
	/** @brief What BeginGameFrame took. */
	std::shared_ptr<const void> TakeTicketPart();
	/** @brief The render half's frame start. */
	void BeginFrame(const Api::ViewPointContext& a_context);
	bool Covered(const Api::ViewCoverage& a_coverage);
	void CaptureRoot(Api::ViewRootCapture& a_capture);
	void CullHiddenSkeleton(Api::CullHiddenNodes& a_nodes);

	void TakeDepthRange(bool a_controlDriven);
	/** @brief The hidden bits under the first-person root as the culls left them, for the next capture. Game thread, in RenderDepth's place. */
	void CullPoint();
	/** @brief The depth range, at RenderDepth's first-person block. Render thread. */
	void DepthDrawPoint(bool a_controlDriven);
	void ExecuteDepth(const Api::ViewPointContext& a_context);
	void ExecuteColour();
	/**
	 * @brief The camera this frame's first-person depth was drawn with: the view projection by rows, jittered, around the eye. a_depthRange is
	 * its viewport's largest depth. False when the frame drew none. Render thread, after ExecuteDepth.
	 */
	bool DrawnCamera(std::array<float, 16>& a_viewProj, RE::NiPoint3& a_eye, float& a_depthRange);
	/** @brief The colour epoch, at Main::RenderFirstPersonView's accumulator render. Render thread. */
	void ColourDrawPoint();
	std::string Report();

	void InstallHooks(Api::InstallContext& a_context);
	// Before any hook is written.
	void PreflightHooks();

	/** @brief The subtree's logs, on Core's root view events. */
	void SubscribeRootViewChecks();
}
