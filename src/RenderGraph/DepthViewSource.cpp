#include "RenderGraph/DepthViewSource.h"
#include "Snapshot/EngineReads.h"

#include "EnginePorts/Targets/TargetRef.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Globals.h"

namespace RenderGraph
{
	DepthViewSource DepthViewSource::Of(ID3D11ShaderResourceView* a_view)
	{
		namespace Tripwire = RenderGraph::Engine::Tripwire;
		namespace Targets = RenderGraph::Engine::Targets;
		DepthViewSource source;
		if (!a_view || !CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer))
			return source;
		if (Tripwire::IsHandle(a_view)) {
			if (const auto target = Targets::Identify(static_cast<const ID3D11View*>(a_view)); target && target->kind == Targets::Kind::Depth) {
				source.engineDepth = target->index;
				return source;
			}
		} else {
			winrt::com_ptr<ID3D11Resource> resource;
			a_view->GetResource(resource.put());
			const auto& depthStencils = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)->GetDepthStencilData().depthStencils;
			for (std::uint32_t i = 0; resource && i < static_cast<std::uint32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kTOTAL); ++i)
				if (depthStencils[i].texture && Tripwire::Unwrap(depthStencils[i].texture) == Tripwire::Unwrap(static_cast<ID3D11Texture2D*>(resource.get()))) {
					source.engineDepth = i;
					return source;
				}
		}
		source.other.copy_from(a_view);
		return source;
	}

	FrameAnchors::Texture DepthViewSource::Resolve(const char* a_id) const
	{
		if (engineDepth != UINT32_MAX)
			return FrameAnchors::EngineTexture(FrameAnchors::Depth(engineDepth));
		return FrameAnchors::ImportDepthView(a_id, other.get());
	}
}
