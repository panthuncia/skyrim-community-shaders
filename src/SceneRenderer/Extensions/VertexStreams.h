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
	// What select gets on the render thread. It answers with buffer.
	class VertexStreamSelect
	{
	public:
		const std::shared_ptr<void>& state;
		const std::shared_ptr<org::VersionedBuffer>* buffer = nullptr;  // null means none

		template <class T>
		const T& State() const
		{
			return *static_cast<const T*>(state.get());
		}
	};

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
	struct VertexStreamEntry
	{
		bool registered = false;
		std::string name;
		Api::VertexStreamContribution contribution;
	};

	void ResolveVertexStream(const Api::VertexStreamContribution& a_registered);
	const VertexStreamEntry& VertexStream();
	// Whether the stream's objects are DCLF's. Builds embed the buffer's address only then.
	bool VertexStreamTaken();
	// The scene resources call order: the stream's resources first, then the rest in registration order.
	std::span<const std::uint32_t> SceneResourcesOrder();
	bool VertexStreamResources(std::uint32_t a_resources);

	// Render thread, after scene resources setup. The stream's buffer, or null.
	std::shared_ptr<org::VersionedBuffer> SelectVertexStream(const std::vector<std::shared_ptr<void>>& a_states);
	// Render thread, first in a commit. Returns the rows sent, or 0 without a stream.
	std::uint32_t UploadVertexStream(const org::services::NamedVersions& a_adopted, std::span<const Api::VertexStreamRow> a_rows, const Draws::SceneBuffers& a_scene,
		Draws::CommitUploads& a_uploads);
}
