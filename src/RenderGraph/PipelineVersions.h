#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace org
{
	class GraphHost;
	class RecordingContext;
}

namespace org::services
{
	class LivePipelineSlot;
	struct PipelineVersion;
}

/**
* @brief Shader hot reload's pipeline versions. Every graph build pins the registry generation it is made at, and its recordings bind each
* live pipeline's version at that pin, which keeps it alive. The revision that carries a new ShaderGeneration is adopted once
* every graph is rebuilt; frames keep the old versions until then, and nothing waits on the render thread.
*/
namespace RenderGraph::PipelineVersions
{
	/** @brief Record time, any thread. The version of a_slot at the pin of a_recording's graph, or the newest for a graph no host built. */
	std::shared_ptr<const org::services::PipelineVersion> VersionFor(const org::services::LivePipelineSlot& a_slot, const org::RecordingContext& a_recording);

	/** @brief Before any graph is built: every graph build pins the generation it is made at. */
	void Attach(org::GraphHost& a_host);

	/** @brief Render owner, once at setup. Installs ShaderGeneration's input producer. */
	void Install();

	/** @brief Owner thread. The generation that build a_build of a_epoch pins. 0 when it is neither attached nor staged. */
	std::uint64_t BuildPin(org::GraphHost& a_host, std::uint32_t a_epoch, std::uint64_t a_build);

	/** @brief Owner thread. Whether every epoch with a graph runs, or has staged, a build at a_generation or newer. a_why names one that does not. */
	bool EveryEpochAt(org::GraphHost& a_host, std::uint64_t a_generation, std::string& a_why);

	/** @brief Any thread. 0 before the first reload's adoption. */
	std::uint64_t Adopted();
}
