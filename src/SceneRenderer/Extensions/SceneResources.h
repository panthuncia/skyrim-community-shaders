#pragma once

#include "SceneRenderer/Api/SceneResources.h"
#include "SceneRenderer/Extensions/Registry.h"
#include "SceneRenderer/Extensions/TableFamilies.h"

#include <ORGModuleServices/GrowableBufferSet.h>
#include <rhi.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace org
{
	class Buffer;
	class RenderGraph;
	class VersionedBuffer;
}

namespace SceneRenderer
{
	struct SceneTables;
	namespace Draws
	{
		struct SceneBuffers;
	}
}

namespace SceneRenderer::Draws
{
	inline constexpr std::array<std::uint32_t, Extensions::kTableFamilySlots> kUnboundedFamilyRows = [] {
		std::array<std::uint32_t, Extensions::kTableFamilySlots> rows{};
		rows.fill(~0u);
		return rows;
	}();

	// What the scene's buffers hold. An object past them waits for the requirement that grows them, drawing and culling nothing. The
	// payload is not covered, because it holds every row of its publication.
	struct SceneFit
	{
		std::uint32_t objects = ~0u;
		std::uint32_t streamVertices = ~0u;  // unbounded without a stream
											 // Per table family, the rows the features' scene resources hold.
		std::array<std::uint32_t, Extensions::kTableFamilySlots> familyRows = kUnboundedFamilyRows;
		bool operator==(const SceneFit&) const = default;
	};
}

namespace SceneRenderer::Api
{
	// On the render thread. Make versioned buffers with Draws::MakeVersioned.
	class SceneResourcesSetup
	{
	public:
		rhi::Device device;

		// Shaders read it through its SRV.
		std::shared_ptr<org::Buffer> StructuredBuffer(std::uint32_t a_elements, std::uint32_t a_stride, const char* a_name, bool a_unorderedAccess = false) const;
	};

	class SceneResourcesGraph
	{
	public:
		org::RenderGraph& graph;
		const std::shared_ptr<void>& state;

		template <class T>
		const T& State() const
		{
			return *static_cast<const T*>(state.get());
		}
	};

	// On the snapshot builder.
	class SceneResourcesRequirements
	{
	public:
		org::services::GrowableBufferSet::Build& build;
		const SceneTables& tables;
		const std::shared_ptr<void>& state;
		std::span<const std::uint32_t> inputs;  // the posted input words
		std::uint32_t objectRows = 0;  // stable object-slot high-water mark

		template <class T>
		const T& State() const
		{
			return *static_cast<const T*>(state.get());
		}
	};

	class SceneResourcesFit
	{
	public:
		const org::services::NamedVersions& sealed;
		const std::shared_ptr<void>& state;
		Draws::SceneFit& fit;

		template <class T>
		const T& State() const
		{
			return *static_cast<const T*>(state.get());
		}
	};

	// Where the depth commit latches each buffer, from offset 0. A versioned buffer is copied into the adopted version.
	class SceneResourcesLatch
	{
	public:
		const std::shared_ptr<void>& state;
		void (*sink)(void* a_context, const std::shared_ptr<org::Buffer>& a_buffer, const std::shared_ptr<org::VersionedBuffer>& a_versioned, std::size_t a_bytes);
		void* context;

		template <class T>
		const T& State() const
		{
			return *static_cast<const T*>(state.get());
		}
		void Latch(const std::shared_ptr<org::Buffer>& a_buffer, std::size_t a_bytes) const { sink(context, a_buffer, nullptr, a_bytes); }
		void Latch(const std::shared_ptr<org::VersionedBuffer>& a_buffer, std::size_t a_bytes) const { sink(context, nullptr, a_buffer, a_bytes); }
	};

	class SceneResourcesSealed
	{
	public:
		const org::services::NamedVersions& sealed;
		const std::shared_ptr<void>& state;

		template <class T>
		const T& State() const
		{
			return *static_cast<const T*>(state.get());
		}
	};
}

namespace SceneRenderer::Extensions
{
	// By registration. A slot may be null.
	using SceneResourceStates = std::vector<std::shared_ptr<void>>;
	using SceneResourceInputs = std::array<std::uint32_t, kSceneResourceInputWords>;

	// Every call below except PostSceneResourceInputs runs the vertex stream's resources first, then the rest in registration order.

	// Render thread. If the vertex stream's gives no state, the rest are skipped.
	SceneResourceStates SetUpSceneResources(rhi::Device a_device);
	// Render thread.
	void RegisterSceneResources(org::RenderGraph& a_graph, const SceneResourceStates& a_states);
	// Snapshot builder.
	void RequireSceneResources(org::services::GrowableBufferSet::Build& a_build, const SceneTables& a_tables, const SceneResourceStates& a_states,
		const SceneResourceInputs& a_inputs);
	// Render thread. Each postInputs writes into its zeroed words of a_out.
	void PostSceneResourceInputs(SceneResourceInputs& a_out);
	// Empty when a_id names none.
	std::span<const std::uint32_t> SceneResourceInputsOf(const SceneResourceInputs& a_inputs, Api::SceneResourcesId a_id);
	// Render thread.
	void LatchSceneResources(const SceneResourceStates& a_states,
		void (*a_sink)(void*, const std::shared_ptr<org::Buffer>&, const std::shared_ptr<org::VersionedBuffer>&, std::size_t), void* a_context);
	void FitSceneResources(const org::services::NamedVersions& a_sealed, const SceneResourceStates& a_states, Draws::SceneFit& a_fit);
	// Snapshot builder, once a revision's set seals and before any of its shapes.
	void SealSceneResources(const org::services::NamedVersions& a_sealed, const SceneResourceStates& a_states);

	// Empty when a_id names none.
	const std::shared_ptr<void>& SceneResourcesStateOf(const Draws::SceneBuffers& a_scene, Api::SceneResourcesId a_id);
	// Thread rules are the feature's.
	template <class T>
	T* SceneResourcesOf(const Draws::SceneBuffers& a_scene, Api::SceneResourcesId a_id)
	{
		return static_cast<T*>(SceneResourcesStateOf(a_scene, a_id).get());
	}
	template <class T>
	std::shared_ptr<T> SharedSceneResourcesOf(const Draws::SceneBuffers& a_scene, Api::SceneResourcesId a_id)
	{
		return std::static_pointer_cast<T>(SceneResourcesStateOf(a_scene, a_id));
	}
}
