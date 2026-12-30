#include "EnginePorts/ImageSpace/FlowMap.h"
#include "EnginePorts/ImageSpace/ImageSpace.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Globals.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/PublishedResources.h"
#include "Snapshot/EngineReads.h"

#include <cstdint>
#include <vector>

namespace RenderGraph::Engine::ImageSpace
{
	namespace
	{
		/** @brief SE 527694 / AE 414616, the NiSourceTexture "FlowMap". Null before it is made. */
		RE::NiSourceTexture*& FlowMapSlot()
		{
			static REL::Relocation<RE::NiSourceTexture**> slot{ REL::RelocationID(527694, 414616) };
			return *slot.get();
		}

		RE::BSGraphics::Texture* FlowMap()
		{
			auto* texture = FlowMapSlot();
			return texture ? texture->rendererTexture : nullptr;
		}

		/** @brief MakeFlowMap's, with a reference of its own. */
		const RE::NiSourceTexture*& SetupMap()
		{
			static const RE::NiSourceTexture* map = nullptr;
			return map;
		}

		const ID3D11Texture2D*& PublishedMap()
		{
			static const ID3D11Texture2D* map = nullptr;
			return map;
		}

		/** @brief As the engine does at the first cell with flowing water (SE 31234), and only while the slot is empty. */
		void MakeFlowMap()
		{
			if (FlowMapSlot())
				return;
			static REL::Relocation<const std::int32_t*> sizeSetting{ REL::RelocationID(501245, 359676) };
			const auto cells = *sizeSetting;
			if (cells <= 0 || cells > 64) {
				RenderGraph::Fatal("ImageSpace", fmt::format("the flow map's size setting is {}", cells));
			}
			const auto size = static_cast<std::uint32_t>(cells) << 6;
			using CreateTexture2D = RE::BSGraphics::Texture*(RE::BSGraphics::Renderer*, std::uint32_t, std::uint32_t, const void*, D3D11_USAGE, DXGI_FORMAT, bool);
			using CreateUav = void(RE::BSGraphics::Renderer*, RE::BSGraphics::Texture*, DXGI_FORMAT, std::uint32_t);  // the last one is the mip
			using MakeSourceTexture = RE::NiSourceTexture*(const RE::BSFixedString*);
			static REL::Relocation<CreateTexture2D*> createTexture{ REL::RelocationID(75511, 77303) };
			static REL::Relocation<CreateUav*> createUav{ REL::RelocationID(75533, 77330) };
			static REL::Relocation<MakeSourceTexture*> makeSourceTexture{ REL::RelocationID(69335, 70717) };
			auto* renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
			if (!renderer)
				RenderGraph::Fatal("ImageSpace", "the engine's renderer is not there at setup, so the flow map cannot be made");
			const std::vector<std::uint8_t> zeros(static_cast<std::size_t>(size) * size * 4, 0);
			auto* texture = createTexture(renderer, size, size, zeros.data(), D3D11_USAGE_DEFAULT, DXGI_FORMAT_R8G8B8A8_UNORM, true);
			if (!texture)
				RenderGraph::Fatal("ImageSpace", "the flow map could not be made");
			createUav(renderer, texture, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
			const RE::BSFixedString name{ "FlowMap" };
			auto* source = makeSourceTexture(&name);
			if (!source)
				RenderGraph::Fatal("ImageSpace", "the flow map's source texture could not be made");
			source->IncRefCount();
			source->rendererTexture = texture;
			FlowMapSlot() = source;
			// The graph's import names this texture for the whole session, even after Unified Water's takes the slot.
			source->IncRefCount();
			SetupMap() = source;
			logger::info("[ORG] ImageSpace: made the water's flow map ({0}x{0}) for the flow copies' pass", size);
		}
	}

	void SetupFlowMap()
	{
		MakeFlowMap();
		auto* map = FlowMap();
		const auto import = FlowMapImport();
		if (!map || !import || !PublishedResources::PublishImport(kFlowMapId, import, Tripwire::Unwrap(map->resourceView)))
			RenderGraph::Fatal("ImageSpace", "the flow map could not be published");
		PublishedMap() = FlowMapTexture();
	}

	bool IsSetupFlowMap(const RE::NiSourceTexture* a_source)
	{
		return a_source && a_source == SetupMap();
	}

	const ID3D11Texture2D* PublishedFlowMap()
	{
		return PublishedMap();
	}

	ID3D11Texture2D* FlowMapTexture()
	{
		auto* map = FlowMap();
		return map && map->texture ? static_cast<ID3D11Texture2D*>(REX::W32::AsReal(map->texture)) : nullptr;
	}

	ID3D11Texture2D* FlowCopyTexture()
	{
		const auto* map = FlowMap();
		return map && map->UAV ? FlowMapTexture() : nullptr;
	}

	FrameAnchors::Texture FlowMapImport()
	{
		auto* map = FlowMap();
		return map ? FrameAnchors::ImportTexture(kFlowMapId, { .texture = FlowMapTexture(), .srv = REX::W32::AsReal(map->resourceView), .uav = REX::W32::AsReal(map->UAV) }) : nullptr;
	}
}
