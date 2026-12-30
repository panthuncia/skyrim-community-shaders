#include "SceneRenderer/Extensions/VertexStreams.h"
#include "SceneRenderer/Extensions/Registry.h"
#include "SceneRenderer/Extensions/SceneResources.h"
#include "SceneRenderer/Render/Internal.h"

namespace SceneRenderer::Extensions
{
	std::shared_ptr<org::VersionedBuffer> SelectVertexStream(std::span<const Api::SceneResourcesState> a_states)
	{
		const auto* stream = VertexStream();
		if (!stream || stream->resources.index >= a_states.size())
			return nullptr;
		for (const auto& group : a_states[stream->resources.index].buffers.groups)
			if (group.unit == Api::SceneBufferGroup::Unit::StreamVertex)
				return group.buffers.front();
		return nullptr;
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
