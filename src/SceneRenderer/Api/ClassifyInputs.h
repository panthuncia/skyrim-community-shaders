#pragma once

#include <cstdint>
#include <string_view>

#include "SceneRenderer/Api/RegistrationId.h"

namespace SceneRenderer::Api
{
	using ClassifyInputId = RegistrationId<struct ClassifyInputTag>;

	/**
	 * @brief A world fact that classification reads, such as whether Terrain Blending is holding terrain back. sample may run on any thread
	 * and reads only the feature's own state. A change drops the classification caches.
	 */
	struct ClassifyInputContribution
	{
		std::string_view name;
		bool (*sample)() = nullptr;
	};
}
