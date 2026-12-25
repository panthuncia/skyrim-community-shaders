#pragma once

// Checks the local shadow lights' events (Gpu/ShadowEvents.h) against the casters the CPU pipeline culls: whether a map the events would
// keep would still show what this render draws. It draws and skips nothing. Off unless CS_DCLF_SHADOW_EVENTS=2, and not for timing: it
// hashes every caster's rows. Included by the shadow site's files only, after Main/Resources.h.

#include "SceneRenderer/Render/Direct/SiteFrame.h"
#include "SceneRenderer/Runtime/KeptState.h"

#include <memory>
#include <span>
#include <vector>

namespace SceneRenderer::Draws
{
	struct PendingView;
	struct ShadowMaterialRow;
}

namespace SceneRenderer::Direct::detail
{
	struct ShadowEventTest;

	/** @brief One shadow commit's check. Render thread, made and finished within the commit. */
	class ShadowEventCheck
	{
	public:
		ShadowEventCheck();

		/**
		 * @brief Has a_view's last cull list its casters. Before the view's culls are dispatched, and nothing for a view that is not a
		 * local light's.
		 * @param a_pipelines The view's pipeline by key slot (RecordBindings::shadowMapRow). It lives as long as the run.
		 */
		void Add(SiteRun& a_run, SiteView& a_site, const Draws::PendingView& a_view, std::span<const std::uint32_t> a_pipelines,
			const KeptView<Draws::ShadowMaterialRow>& a_materials);

		/** @brief After every Add: takes the frame's rows once they are made, and logs the counts now and then. */
		void Finish();

	private:
		std::vector<std::shared_ptr<ShadowEventTest>> tests;
	};
}
