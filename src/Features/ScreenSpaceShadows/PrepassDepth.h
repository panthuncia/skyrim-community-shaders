#pragma once


#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/FrameAnchors.h"

#include <string_view>

namespace ScreenSpaceShadowsDetail
{
	struct DepthSource
	{
		FrameAnchors::Texture resource;
		std::string_view published;

		explicit operator bool() const { return resource || !published.empty(); }
		bool operator==(const DepthSource&) const = default;
	};

	/**
	* @brief Terrain Blending's blended depth in the revisions that blend, else the z-prepass copy, since an import is not ordered after its
	* writer.
	*/
	DepthSource DepthFor(const RenderGraph::Frame::Inputs& a_in);

	const char* DepthLabel(const DepthSource& a_depth);
}
