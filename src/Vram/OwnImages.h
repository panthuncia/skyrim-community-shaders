#pragma once

#include <rhi.h>

#include <cstdint>
#include <string>
#include <vector>

/** @brief The images CS makes with an allocation of their own, outside ORG's tracked resources: GraphResources' exported textures. The native
*  device's are Native::OwnImages. */
namespace Vram
{
	struct OwnImage
	{
		std::string name;
		std::string detail;  // extent, mips and format
		std::uint64_t bytes = 0;
	};

	/** @brief Device::CreateCommittedResource for an image, listed until a_out and what took it over let go. Any thread. */
	rhi::Result CreateOwnImage(rhi::Device a_device, const rhi::ResourceDesc& a_desc, rhi::ResourcePtr& a_out);

	/** @brief Those alive now. Any thread. */
	std::vector<OwnImage> OwnImages();
}
