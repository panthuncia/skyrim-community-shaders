// The face positions vertex stream. A GPU buffer of face shape positions, uploaded by each commit.

#include "Features/DrawcallLimitFix/Features/Faces/Faces.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/BufferRefs.h"
#include "SceneRenderer/Extensions/PassContext.h"
#include "SceneRenderer/Extensions/SceneResources.h"
#include "SceneRenderer/Extensions/VertexStreams.h"
#include "SceneRenderer/Render/Payload/Uploads.h"
#include "SceneRenderer/Render/Payload/Versioned.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"
#include "SceneRenderer/Render/Resources/SceneBufferSet.h"
#include "SceneRenderer/Scene/Model/Tables.h"

#include <Resources/Buffers/Buffer.h>
#include <rhi.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>

namespace DCLF::Features::Faces
{
	namespace
	{
		// In vertices.
		constexpr std::uint32_t kInitialFaceVertices = 1u << 18;

		/** @brief What a region holds. A head's shapes share a snapshot generation, so the place in the snapshot tells them apart. */
		struct FaceRegionUpload
		{
			std::uint32_t count = 0;
			std::uint64_t generation = 0;
			const float* vertices = nullptr;  // compared only
			bool operator==(const FaceRegionUpload&) const = default;
		};

		/** @brief The regions uploaded into this version by their first vertex. No two of them overlap. */
		struct FaceUploads
		{
			org::services::FilledVersion version;
			std::map<std::uint32_t, FaceRegionUpload> regions;
		};

		/** @brief Notes a region's upload and forgets the regions it wrote over. False when the region holds a_upload already. */
		bool NoteUpload(std::map<std::uint32_t, FaceRegionUpload>& a_regions, std::uint32_t a_first, const FaceRegionUpload& a_upload)
		{
			auto at = a_regions.lower_bound(a_first);
			if (at != a_regions.end() && at->first == a_first && at->second == a_upload)
				return false;
			if (at != a_regions.begin())
				if (const auto before = std::prev(at); std::uint64_t(before->first) + before->second.count > a_first)
					a_regions.erase(before);
			while (at != a_regions.end() && at->first < std::uint64_t(a_first) + a_upload.count)
				at = a_regions.erase(at);
			a_regions.emplace_hint(at, a_first, a_upload);
			return true;
		}

		/** @brief One float4 per vertex of each drawn face shape. Render thread, except for the handle. */
		struct FacePositions
		{
			Draws::Versioned positions;
			FaceUploads uploaded;
		};

		std::shared_ptr<org::Buffer> DeviceBuffer(std::uint64_t a_bytes, const char* a_name)
		{
			auto created = org::Buffer::CreateShared(rhi::ContentLifetime::Persistent, rhi::HeapType::DeviceLocal, a_bytes, false);
			created->SetName(a_name);
			return created;
		}

		// Without a buffer view ref there is no state, and the scene's tables are not made.
		std::shared_ptr<void> Setup(const Api::SceneResourcesSetup& a_setup)
		{
			auto state = std::make_shared<FacePositions>();
			state->positions = Draws::MakeVersioned(DeviceBuffer(std::uint64_t(a_setup.smallStart ? 1024u : kInitialFaceVertices) * Draws::kStreamVertexBytes,
														"cs.dclf.face-positions"),
				{ .extent = { 0, Draws::kStreamVertexBytes, 0 } });
			// Only checks that a ref can be made. Readers use each sealed version's ref.
			if (!RenderGraph::DeclaredRefOf(a_setup.device, *state->positions->Get()))
				return nullptr;
			return state;
		}

		void RegisterGraph(const Api::SceneResourcesGraph& a_graph)
		{
			Draws::Register(a_graph.graph, org::ResourceIdentifier("cs.dclf.face-positions"), a_graph.State<FacePositions>().positions);
		}

		void Require(const Api::SceneResourcesRequirements& a_requirements)
		{
			std::uint64_t faceVertices = 0;
			for (const auto& stream : a_requirements.tables.streamRows)
				if (stream.object != Api::VertexStreamRow::kNoObject)
					faceVertices = std::max<std::uint64_t>(faceVertices, std::uint64_t(stream.first) + stream.count);
			Draws::SceneBufferSet::Get().Require(a_requirements.build, a_requirements.State<FacePositions>().positions, faceVertices);
		}

		void Fit(Api::SceneResourcesFit& a_fit)
		{
			a_fit.fit.streamVertices = static_cast<std::uint32_t>(std::min<std::uint64_t>(Draws::NamedUnits(a_fit.sealed, a_fit.State<FacePositions>().positions), UINT32_MAX));
		}

		void Select(Api::VertexStreamSelect& a_select)
		{
			a_select.buffer = &a_select.State<FacePositions>().positions;
		}

		// Uploads a region only when the version does not already hold the head's current snapshot.
		// A region past the version's vertices waits for the growth.
		std::uint32_t Upload(const Api::VertexStreamUpload& a_upload)
		{
			auto& uploaded = a_upload.State<FacePositions>().uploaded;
			const auto& version = a_upload.adopted.Of(a_upload.buffer);
			if (!uploaded.version.Holds(version)) {
				uploaded.regions.clear();
				uploaded.version.Filled(version);
			}
			std::uint32_t count = 0;
			for (const auto& stream : a_upload.rows) {
				if (stream.object == Api::VertexStreamRow::kNoObject || std::uint64_t(stream.first) + stream.count > version.units)
					continue;
				if (!NoteUpload(uploaded.regions, stream.first, { stream.count, stream.generation, stream.vertices }))
					continue;
				a_upload.uploads(a_upload.buffer, stream.vertices, std::size_t(stream.count) * Draws::kStreamVertexBytes, std::uint64_t(stream.first) * Draws::kStreamVertexBytes);
				++count;
			}
			return count;
		}
	}

	void RegisterPositions(Api::InstallContext& a_context)
	{
		const auto resources = a_context.RegisterSceneResources({ .name = "face-positions", .setup = &Setup, .registerGraph = &RegisterGraph, .require = &Require, .fit = &Fit });
		a_context.RegisterVertexStream({ .name = "face positions", .entryClass = Api::EntryClass::DynamicShape, .resources = resources, .select = &Select, .upload = &Upload });
	}
}
