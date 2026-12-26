#include "VanillaBinding.h"
#include "Snapshot/EngineReads.h"

#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/TerrainBlending/TerrainBlendingPasses.h"
#include "Globals.h"
#include "RenderGraph/PublishedResources.h"
#include "Util.h"

#include <array>
#include <winrt/base.h>

namespace VanillaBinding
{
	namespace
	{
		// Held, so the view lives while a graph pass may still look it up.
		winrt::com_ptr<ID3D11ShaderResourceView> lastSceneDepth;
		std::string_view lastSceneDepthId;

		constexpr std::string_view kZPrepassCopyId = "Engine::Depth::kPOST_ZPREPASS_COPY";
		constexpr std::array kSceneDepthIds{ TerrainBlendingPasses::kBlendedDepth16Id, TerrainBlendingPasses::kBlendedDepthId, kZPrepassCopyId };

		std::string_view SceneDepthIdOf(const ID3D11ShaderResourceView* a_view)
		{
			if (!a_view)
				return {};
			// Terrain Blending first: the engine's field can hold its blended depth.
			for (const auto id : kSceneDepthIds)
				if (PublishedResources::IsExportOf(a_view, id))
					return id;
			auto* renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
			const auto* copy = renderer ? RenderGraph::Engine::Tripwire::Unwrap(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV) : nullptr;
			return a_view == copy ? kZPrepassCopyId : std::string_view{};
		}
	}

	void NoteSceneDepth()
	{
		auto* srv = Util::GetCurrentSceneDepthSRV(true);
		lastSceneDepth.copy_from(srv);
		// Named now, while the view is the texture's current version.
		lastSceneDepthId = SceneDepthIdOf(srv);
	}

	ID3D11ShaderResourceView* LastSceneDepth()
	{
		return lastSceneDepth.get();
	}

	std::string_view LastSceneDepthId()
	{
		return lastSceneDepthId;
	}

	std::span<const std::string_view> SceneDepthIds()
	{
		return kSceneDepthIds;
	}
}
