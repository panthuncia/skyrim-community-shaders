#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <memory>
#include <string_view>

/**
* @brief TruePBR's glints noise on the render graph.
*
* The noise never changes, so a gated pass fills it once, at EarlyPrepass, before every reader. DCLF reads it at t20 once the fill ran.
* A setup failure is fatal. Render thread throughout.
*/
class GlintsNoise : public RenderGraph::Port<GlintsNoise>
{
public:
	static constexpr std::string_view kName = "TruePBR glints";

	static constexpr std::string_view kNoiseId = "TruePBR::GlintsNoise";

	/** @brief At TruePBR::PostSetupResources. */
	void Setup();

	/** @brief A run with the fill was submitted, so later work sees it filled. */
	bool Filled() const;

	/** @brief Rebuilds the fill program and fills again. A failed compile keeps the last fill. */
	void ClearShaderCache();
	~GlintsNoise();

	struct Impl;

private:
	friend class RenderGraph::Port<GlintsNoise>;
	GlintsNoise();

	std::shared_ptr<Impl> impl;
	std::uint64_t programSerial = 0;  // counts the reloads
};
