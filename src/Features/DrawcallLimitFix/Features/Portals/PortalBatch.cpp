#include "Features/DrawcallLimitFix/Features/Portals/PortalBatch.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalContext.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalPrograms.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalViews.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/PassContext.h"
#include "SceneRenderer/Extensions/SceneResources.h"
#include "SceneRenderer/Gpu/SetupPrograms.h"
#include "SceneRenderer/Render/Resources/Helpers.h"
#include "SceneRenderer/Settings/Switches.h"

namespace DCLF::Features::Portals
{
	void RegisterBatch(org::RenderGraph& a_graph, const Batch& a_batch)
	{
		const auto add = [&](const char* suffix, const Draws::Versioned& buffer) {
			Draws::Register(a_graph, org::ResourceIdentifier(a_batch.name + suffix), buffer);
		};
		add("-queries", a_batch.queries);
		add("-results", a_batch.results);
	}

	namespace
	{
		const SetupPrograms::Compute kBatchProgram{ "DCLF portal batch", [] {
													   ComputeProgram::Desc desc{ .source = "DrawcallLimitFix/PortalBatchCS.hlsl", .entry = L"Inline", .constantWords = 8 };
													   if (RegisteredSwitchValue("CS_DCLF_PORTAL_UNIFORM_SCAN") == "1")
														   desc.defines.emplace_back(L"DCLF_PORTAL_UNIFORM_SCAN", L"1");
													   return desc;
												   } };
	}

	std::shared_ptr<Batch> CreateBatch(const Api::SceneResourcesSetup& a_setup, std::string a_name)
	{
		auto batch = std::make_shared<Batch>();
		batch->name = std::move(a_name);
		batch->program = kBatchProgram.Get();
		const auto buffer = [&](std::uint32_t stride, const char* suffix, std::uint32_t count) {
			return Draws::MakeVersioned(a_setup.StructuredBuffer(count, stride, (batch->name + suffix).c_str(), true), { .extent = { 0, stride, stride } });
		};
		const auto roots = a_setup.smallStart ? 4u : 4096u;
		batch->queries = buffer(sizeof(DCLF::Portals::Query), "-queries", roots);
		batch->results = buffer(sizeof(DCLF::Portals::Result), "-results", roots);
		return batch;
	}
}
