#pragma once

// Without a stream, every draw's second stream repeats its first.

#include "SceneRenderer/Api/VertexStreams.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace org
{
	class VersionedBuffer;
	namespace services
	{
		class NamedVersions;
	}
}

namespace SceneRenderer::Draws
{
	struct SceneBuffers;
	class CommitUploads;
}

namespace SceneRenderer::Api
{
	class VertexStreamUpload
	{
	public:
		const org::services::NamedVersions& adopted;
		std::span<const VertexStreamRow> rows;
		const std::shared_ptr<org::VersionedBuffer>& buffer;
		const std::shared_ptr<void>& state;
		Draws::CommitUploads& uploads;

		template <class T>
		T& State() const
		{
			return *static_cast<T*>(state.get());
		}
	};
}

namespace SceneRenderer::Extensions
{
	// Null without a stream.
	const Api::VertexStreamContribution* VertexStream();

	// Render thread, after scene resources setup. The stream's buffer, or null.
	std::shared_ptr<org::VersionedBuffer> SelectVertexStream(std::span<const Api::SceneResourcesState> a_states);
	// Render thread, first in a commit. Returns the rows sent, or 0 without a stream.
	std::uint32_t UploadVertexStream(const org::services::NamedVersions& a_adopted, std::span<const Api::VertexStreamRow> a_rows, const Draws::SceneBuffers& a_scene,
		Draws::CommitUploads& a_uploads);
}
