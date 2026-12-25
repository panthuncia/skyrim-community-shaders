// D3D12's descriptor tables of the frame record's textures.
#include "RenderGraph/Fatal.h"
#include "SceneRenderer/Render/Internal.h"

#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/RenderGraph/RenderGraph.h>
#include <Render/Runtime/IDescriptorService.h>

namespace SceneRenderer::Draws
{
	/** @brief The tables Hold gives out. One comes back when its last holder lets go, which is after the GPU's last use. */
	struct FrameTextureTables::Pool
	{
		explicit Pool(std::shared_ptr<org::runtime::IDescriptorService> a_service) :
			service(std::move(a_service)) {}
		~Pool()
		{
			for (auto& table : free)
				Retire(table);
		}

		std::vector<rhi::DescriptorSlot> Allocate()
		{
			auto slots = service->AllocateDescriptorSlotRange(rhi::DescriptorHeapType::CbvSrvUav, true, kTextureRegisters);
			if (slots.size() != kTextureRegisters)
				::RenderGraph::Fatal("DCLF frame textures", fmt::format("the descriptor service gave no range of {} slots", kTextureRegisters));
			return slots;
		}
		void Retire(std::vector<rhi::DescriptorSlot>& a_table)
		{
			for (const auto& slot : a_table)
				service->RetireDescriptorSlot(slot);
			a_table.clear();
		}
		std::vector<rhi::DescriptorSlot> Take()
		{
			{
				std::scoped_lock hold(lock);
				if (!free.empty()) {
					auto table = std::move(free.back());
					free.pop_back();
					return table;
				}
			}
			return Allocate();
		}
		void Return(std::vector<rhi::DescriptorSlot> a_table)
		{
			std::scoped_lock hold(lock);
			free.push_back(std::move(a_table));
		}

		std::shared_ptr<org::runtime::IDescriptorService> service;
		std::mutex lock;
		std::vector<std::vector<rhi::DescriptorSlot>> free;
	};

	std::shared_ptr<FrameTextureTables> FrameTextureTables::Create(rhi::Device a_device)
	{
		auto* host = RenderGraphRuntime::Get().Host();
		auto service = host && org::host::Graph(*host) ? org::host::Graph(*host)->RetainDescriptorService() : nullptr;
		if (!service) {
			logger::error("[DCLF] frame texture tables: no descriptor service");
			return nullptr;
		}
		return std::make_shared<FrameTextureTables>(a_device, std::move(service));
	}

	FrameTextureTables::FrameTextureTables(rhi::Device a_device, std::shared_ptr<org::runtime::IDescriptorService> a_service) :
		device(a_device), pool(std::make_shared<Pool>(std::move(a_service))) {}

	FrameTextureTables::~FrameTextureTables()
	{
		for (auto& [lease, table] : byLease)
			pool->Retire(table);
	}

	rhi::DescriptorSlot FrameTextureTables::TableOf(const org::RunRef& a_run)
	{
		std::scoped_lock hold(lock);
		auto& table = byLease[a_run.lease];
		if (table.empty())
			table = pool->Allocate();
		return table.front();
	}

	std::uint32_t FrameTextureTables::First(const org::RunRef& a_run)
	{
		return TableOf(a_run).index;
	}

	void FrameTextureTables::Copy(const rhi::DescriptorSlot& a_first)
	{
		if (const auto result = device.CopyShaderResourceViews(a_first, { current.data(), kTextureRegisters }); result != rhi::Result::Ok) {
			std::string indices;
			for (std::uint32_t t = 0; t < kTextureRegisters; ++t)
				indices += fmt::format(" t{}={}", t, current[t]);
			::RenderGraph::Fatal("DCLF frame textures", fmt::format("the frame record's views could not be copied ({}):{}", static_cast<int>(result), indices));
		}
	}

	void FrameTextureTables::Write(const org::RunRef& a_run, std::span<const std::uint32_t, kTextureRegisters> a_textures)
	{
		std::ranges::copy(a_textures, current.begin());
		written = true;
		held.reset();
		// Every slot, every time: a view can be made again in the same slot, so an equal index may name another texture.
		Copy(TableOf(a_run));
	}

	void FrameTextureTables::Carry(const org::RunRef& a_run)
	{
		// Before the first record nothing draws.
		if (written)
			Copy(TableOf(a_run));
	}

	std::shared_ptr<const FrameTextureTables::Held> FrameTextureTables::Hold()
	{
		if (held)
			return held;
		if (!written)
			::RenderGraph::Fatal("DCLF frame textures", "a table was asked for before the first frame record");
		struct Table final : Held
		{
			std::vector<rhi::DescriptorSlot> slots;
			std::shared_ptr<Pool> pool;
			~Table() override { pool->Return(std::move(slots)); }
		};
		auto table = std::make_shared<Table>();
		table->pool = pool;
		table->slots = pool->Take();
		table->first = table->slots.front().index;
		Copy(table->slots.front());
		held = std::move(table);
		return held;
	}
}
