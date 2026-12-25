#pragma once
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"

#include <Render/RunRef.h>

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

// D3D12's descriptor tables of the frame record's textures, which the main layouts bind (DrawPipelines.h, kFramePushTextures).

namespace org::runtime
{
	class IDescriptorService;
}

namespace SceneRenderer::Draws
{
	/**
	 * @brief The frame record's texture registers as bound descriptor tables, a slot per register. A stage then samples a frame texture
	 * without loading its heap index from the record for every pixel.
	 *
	 * A recorded list names its table's first slot, and is submitted again in later frames with other textures. So a table belongs to a
	 * run's lease index. The run's commit writes it, next to the record, before the submission. ORG gives a lease to a new run only once the
	 * GPU is done with the last one, so a table never changes while it is read. Recordings that are not submitted again take a table of
	 * their own (Hold).
	 */
	class FrameTextureTables
	{
	public:
		/** @brief A range of kTextureRegisters slots. It never changes while it is held. */
		class Held
		{
		public:
			virtual ~Held() = default;
			std::uint32_t first = 0;
		};

		/** @brief Null, and it logs, when there is no descriptor service. */
		static std::shared_ptr<FrameTextureTables> Create(rhi::Device a_device);

		FrameTextureTables(rhi::Device a_device, std::shared_ptr<org::runtime::IDescriptorService> a_service);
		~FrameTextureTables();
		FrameTextureTables(const FrameTextureTables&) = delete;
		FrameTextureTables& operator=(const FrameTextureTables&) = delete;

		/** @brief Any thread. The first slot of the run's table, for a recording to bind. */
		std::uint32_t First(const org::RunRef& a_run);

		/** @brief Render thread, inside the run's commit. Writes the textures of the record the run's draws read. */
		void Write(const org::RunRef& a_run, std::span<const std::uint32_t, kTextureRegisters> a_textures);

		/** @brief Render thread, inside the run's commit. Gives a run that draws with the last written record its textures. */
		void Carry(const org::RunRef& a_run);

		/**
		 * @brief Render thread, after a Write. A table of the last written record's textures. Keep it until the GPU is done with the work
		 * that binds it.
		 */
		std::shared_ptr<const Held> Hold();

	private:
		struct Pool;
		void Copy(const rhi::DescriptorSlot& a_first);
		rhi::DescriptorSlot TableOf(const org::RunRef& a_run);

		rhi::Device device;
		std::shared_ptr<Pool> pool;
		std::mutex lock;  // byLease: recording threads make tables too
		std::unordered_map<std::uint32_t, std::vector<rhi::DescriptorSlot>> byLease;
		// The render thread's.
		std::array<std::uint32_t, kTextureRegisters> current{};
		bool written = false;
		std::shared_ptr<const Held> held;  // current's table, once asked for
	};
}
