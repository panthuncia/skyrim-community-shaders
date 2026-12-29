#pragma once

#include "EnginePorts/Textures/GpuTextures.h"
#include "RenderGraph/Fatal.h"

#include <Render/Runtime/NullViews.h>

#include <array>
#include <string_view>

namespace DCLF
{
	/** @brief The null descriptors a port binds for inputs a frame does not have. They read zero, have zero size, and live as long as this does. */
	class NullTextures
	{
	public:
		using Kind = org::runtime::NullViewKind;

		/** @param a_port For the fatal message when a null cannot be made. */
		explicit NullTextures(std::string_view a_port) :
			port(a_port) {}

		/** @brief The heap index. Render thread. */
		std::uint32_t operator()(Kind a_kind)
		{
			auto& binding = held[static_cast<std::size_t>(a_kind)];
			if (!binding)
				binding = GpuTextures::Get().NullBinding(a_kind);
			if (!binding)
				RenderGraph::Fatal(port, "a null descriptor could not be made");
			return binding.index;
		}

	private:
		std::string_view port;
		std::array<GpuTextures::Binding, static_cast<std::size_t>(Kind::Count)> held{};
	};
}
