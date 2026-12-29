#pragma once

#include <ORGModuleServices/Async/ArtifactResources.h>
#include <ORGModuleServices/Async/GraphScheduler.h>
#include <ORGModuleServices/Async/StateGraphTypes.h>
#include <ORGModuleServices/Async/VersionGrowthArtifact.h>
#include <ORGModuleServices/Async/VersionedBufferPosts.h>
#include <ORGModuleServices/Async/WindowGates.h>
#include <ORGModuleServices/VersionedBufferBuild.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace SceneRenderer::Runtime
{
	/**
	 * @brief The artifact kinds of DCLF's state graph (dclf-architecture.md, "The design"). A newer request for a texture window supersedes an
	 * unstarted older one. The other kinds are exact and never coalesced.
	 */
	enum class SceneArtifact : std::uint32_t
	{
		BufferVersion,  // a versioned buffer's next version, made and filled as graph work (PostGrowth)
		PayloadPart,    // a scene payload part's next version, built from its predecessor (PostPayloadPart)
		TextureWindow,  // a streamed texture's window, read and made on the streaming domain
		TextureGate,    // a request waiting on a texture's base window (ReadyGateAtLeast), which then runs
		Count
	};

	/** @brief Made on the preparation pool, with done run on the coordinator lane. */
	using GrowthWork = org::async::VersionGrowthWork;

	/** @brief built runs on the producer's thread once the version is made, before it is frozen. Must not throw. */
	struct PayloadPartTag
	{
		std::function<void(const org::services::PublishedBufferVersion& a_version)> built;
	};
	/** @brief On the coordinator lane: the version once GPU ready, or null and why. */
	using PayloadPartDone = org::services::VersionedBufferDone;

	class SceneGraph
	{
	public:
		using Graph = org::async::StateGraph<org::async::DefaultStateGraphTypes>;

		/** @brief a_scheduler must be the executor whose Layout the graph is built for. */
		explicit SceneGraph(std::shared_ptr<org::async::GraphScheduler> a_scheduler);
		SceneGraph(const SceneGraph&) = delete;
		SceneGraph& operator=(const SceneGraph&) = delete;

		Graph& Get();

		/**
		 * @brief Lock-free. Only the render thread posts, and it keeps the waits, dropping finished ones at its next post. False when the graph is
		 * shutting down, and then done never runs.
		 */
		bool PostGrowth(GrowthWork a_work);
		/**
		 * @brief Lock-free, from the snapshot builder only. Built on the preparation pool, where an exhausted pool suspends it until a backing
		 * frees. Each version gets its own address, released once a_done runs. False when the graph is shutting down, and then a_done never runs.
		 */
		bool PostPayloadPart(org::services::VersionedBufferBuildInput a_input, PayloadPartDone a_done);
		/**
		 * @brief Any thread, lock-free. A later revision replaces this one if not started. a_build returns what the window still waits for, such as
		 * its upload, or null when it is already GPU ready.
		 */
		bool PostTextureWindow(std::uint64_t a_texture, std::uint64_t a_revision, std::function<std::shared_ptr<const org::async::GpuSubmissionSet>()> a_build);
		/** @brief The texture is gone, so its window's address goes too. */
		void RetireTextureWindow(std::uint64_t a_texture);
		/** @brief Runs a_run once the texture's window reaches a_revision and is GPU ready. False when shutting down, and then a_run never runs. */
		bool PostTextureGate(std::uint64_t a_texture, std::uint64_t a_revision, std::function<void()> a_run);
		/** @brief Any thread. For a report. */
		std::string DescribeTextureWindow(std::uint64_t a_texture) const;

	private:
		std::unique_ptr<Graph> graph;
		std::unique_ptr<org::async::VersionGrowthPosts<org::async::DefaultStateGraphTypes>> growths;            // the posting thread's
		std::unique_ptr<org::services::VersionedBufferPosts<org::async::DefaultStateGraphTypes>> payloadParts;  // the snapshot builder's
		std::unique_ptr<org::async::WindowGates<org::async::DefaultStateGraphTypes>> textureGates;
	};
}
