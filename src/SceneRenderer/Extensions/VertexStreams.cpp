#include "SceneRenderer/Extensions/VertexStreams.h"
#include "SceneRenderer/Extensions/CoordinatorComponents.h"
#include "SceneRenderer/Extensions/Registry.h"
#include "SceneRenderer/Extensions/SceneResources.h"
#include "SceneRenderer/Render/Internal.h"

namespace SceneRenderer::Extensions
{
	namespace
	{
		// Written only during InstallFeatures.
		std::vector<std::uint32_t> resourcesOrder;
	}

	void ResolveSceneResourcesOrder()
	{
		const auto* stream = VertexStream();
		if (stream)
			resourcesOrder.push_back(stream->resources.index);
		for (std::uint32_t i = 0; i < RegisteredSceneResources().size(); ++i)
			if (!stream || i != stream->resources.index)
				resourcesOrder.push_back(i);
	}

	std::span<const std::uint32_t> SceneResourcesOrder() { return resourcesOrder; }

	bool VertexStreamTaken()
	{
		const auto* stream = VertexStream();
		return stream && EntryClassTaken(stream->entryClass);
	}

	bool VertexStreamResources(std::uint32_t a_resources)
	{
		const auto* stream = VertexStream();
		return stream && stream->resources.index == a_resources;
	}

	std::shared_ptr<org::VersionedBuffer> SelectVertexStream(const std::vector<std::shared_ptr<void>>& a_states)
	{
		const auto* stream = VertexStream();
		if (!stream || stream->resources.index >= a_states.size() || !a_states[stream->resources.index])
			return nullptr;
		Api::VertexStreamSelect select{ a_states[stream->resources.index] };
		stream->select(select);
		return select.buffer ? *select.buffer : nullptr;
	}

	std::uint32_t UploadVertexStream(const org::services::NamedVersions& a_adopted, std::span<const Api::VertexStreamRow> a_rows, const Draws::SceneBuffers& a_scene,
		Draws::CommitUploads& a_uploads)
	{
		ZoneScopedN("CS.DCLF.UploadVertexStream");
		const auto* stream = VertexStream();
		if (!stream || !a_scene.vertexStream)
			return 0;
		const auto& state = SceneResourcesStateOf(a_scene, stream->resources);
		if (!state)
			return 0;
		return stream->upload({ a_adopted, a_rows, a_scene.vertexStream, state, a_uploads });
	}
}
