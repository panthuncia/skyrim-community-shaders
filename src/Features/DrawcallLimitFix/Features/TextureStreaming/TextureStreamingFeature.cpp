#include "Features/DrawcallLimitFix/Features/TextureStreaming/TextureStreaming.h"

#include "EnginePorts/Textures/GpuTextures.h"
#include "EnginePorts/Textures/TextureFeedback.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/Commits.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Runtime/SceneGraph.h"
#include "SceneRenderer/Scene/Model/Lookups.h"
#include "SceneRenderer/Scene/Model/Publication.h"
#include "State.h"
#include "TextureStreaming/Streamer.h"

#include <memory>
#include <vector>

namespace DCLF::Features::Streaming
{
	namespace
	{
		void Commit(const Api::CommitContext& a_commit)
		{
			if (a_commit.kind == Api::CommitKind::Colour)
				TextureFeedback::NoteColourCommit();
		}

		/** @brief Null without a window build, else done once it is installed. */
		std::shared_ptr<const org::async::GpuSubmissionSet> Readiness(std::shared_ptr<TextureStreaming::PendingWindow> a_pending)
		{
			if (!a_pending)
				return nullptr;
			auto set = std::make_shared<org::async::GpuSubmissionSet>();
			set->isSubmitted = [] { return true; };
			set->isComplete = [a_pending] { return a_pending->Done(); };
			set->subscribe = [a_pending](std::function<void()> a_wake) { a_pending->Subscribe(std::move(a_wake)); };
			set->describe = [] { return std::string("texture window upload (render graph)"); };
			set->completionNotificationsAreAuthoritative = true;
			return set;
		}

		// To the host, after the colour epoch's draws.
		std::shared_ptr<org::RenderPass> MakeFeedbackReadback(const Api::PassContext&)
		{
			if (!TextureStreaming::Enabled())
				return nullptr;
			TextureFeedback::Ensure();
			return TextureFeedback::MakeReadbackPass();
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterPass({ .key = "texture-streaming.feedback-readback", .passName = "cs.dclf.texture-feedback-readback", .kind = Api::PassKind::Copy, .make = &MakeFeedbackReadback, .cpuPipeline = true });
			if (!TextureStreaming::Enabled())
				return;
			a_context.RegisterCommitHook({ .name = "texture-streaming", .commit = &Commit });

			TextureStreaming::SetScheduler({ [](TextureStreaming::TextureId a_id, std::uint64_t a_revision, std::uint32_t a_top) {
												SceneRenderer::Runtime::SceneGraph::Shared().PostTextureWindow(a_id, a_revision,
													[a_id, a_top] { return Readiness(TextureStreaming::BuildWindowAsync(a_id, a_top)); });
											},
				[](TextureStreaming::TextureId a_id) { SceneRenderer::Runtime::SceneGraph::Shared().RetireTextureWindow(a_id); } });
			TextureStreaming::SetWindowListener([](const ID3D11ShaderResourceView* a_shell) { GpuTextures::Get().NoteViewChanged(a_shell); });
			TextureStreaming::SetDemandSource(&Demand, [] { FrameValues::Get().RequestSpheres(FrameValues::SphereReader::Streaming, &TextureStreaming::DemandReady); });
		}
	}

	Api::Feature Feature()
	{
		return { "texture-streaming", &Install };
	}

	void ReportBindings()
	{
		const auto scene = LatestPublishedScene();
		if (!scene.lookups)
			return;
		std::uint64_t views = 0, current = 0, supersededWaiting = 0, missed = 0, unresolved = 0;
		std::vector<std::string> samples;
		const auto& materials = scene.lookups->materials;
		for (std::size_t slot = 0; slot < materials.size(); ++slot) {
			const auto& entry = materials[slot];
			if (!entry.key.first)
				continue;
			for (std::size_t t = 0; t < entry.views.size(); ++t) {
				const auto* view = entry.views[t];
				std::string path;
				std::uint32_t resident = 0, wanted = 0;
				if (!view || !TextureStreaming::Describe(view, path, resident, wanted))
					continue;
				++views;
				const void* owner = entry.bindingBlock ? entry.bindingBlock->textures[t].get() : nullptr;
				if (!entry.resolved || !owner || GpuTextures::ImportedIndex(owner) == GpuTextures::kInvalid) {
					++unresolved;
					continue;
				}
				winrt::com_ptr<ID3D11ShaderResourceView> window;
				window.attach(TextureStreaming::CurrentWindow(const_cast<ID3D11ShaderResourceView*>(view)));
				if (GpuTextures::ImportedWindow(owner) == window.get()) {
					++current;
					continue;
				}
				const bool superseded = GpuTextures::Superseded(owner);
				++(superseded ? supersededWaiting : missed);
				if (samples.size() < 24)
					samples.push_back(std::format("{} slot {} tex {} resident {} wanted {} {}", path, slot, t, resident, wanted, superseded ? "superseded" : "MISSED"));
			}
		}
		logger::info("[TextureStreaming] materials' views of shells: {}: {} draw the current window, {} a window a swap replaced and not re-resolved yet, {} a replaced window with no swap seen, {} unresolved or given up",
			views, current, supersededWaiting, missed, unresolved);
		for (const auto& sample : samples)
			logger::info("[TextureStreaming]   stale: {}", sample);
	}
}
