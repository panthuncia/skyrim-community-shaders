#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

namespace FrameAnchors
{
	struct ClientDesc;
}

/**
* @brief TruePBR's glints noise on the render graph.
*
* The 128x128 noise never changes, so a gated pass at EarlyPrepass fills it once after Setup. That anchor runs before every reader.
* The texture is persistent and published for DCLF, which reads it at t20 once the fill ran.
* A setup failure is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class ORGGlintsNoise : public RenderGraph::Port<ORGGlintsNoise>
{
public:
	static constexpr std::string_view kName = "TruePBR glints";

	/** @brief The noise texture's published id. */
	static constexpr std::string_view kNoiseId = "TruePBR::GlintsNoise";

	/** @brief At TruePBR::PostSetupResources. A failure is fatal. */
	void Setup();

	/** @brief A run with the fill was submitted, so later work sees it filled. */
	bool Filled() const;

	/** @brief Rebuilds the fill program and fills again. A failed compile keeps the last fill. */
	void ClearShaderCache();
	~ORGGlintsNoise();

	struct Impl;

private:
	friend class RenderGraph::Port<ORGGlintsNoise>;
	ORGGlintsNoise();

	/** @brief The fill's registration for the current program, made when a revision starts. A new one fills again. Fatal on failure. */
	bool MakeClient(const std::shared_ptr<Impl>& a_impl, FrameAnchors::ClientDesc& a_client);

	/** @brief Declares the client once, on the program serial a shader reload raises. A later call evaluates it again. */
	void DeclareClient();

	std::shared_ptr<Impl> impl;
	std::uint64_t programSerial = 0;  // the client's key: raised when a reload replaces the program
};
