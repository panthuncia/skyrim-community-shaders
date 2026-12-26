#pragma once

#include "EnginePorts/Textures/GpuTextures.h"
#include "RenderGraph/Fatal.h"

#include <Render/Runtime/NullViews.h>

#include <array>
#include <string_view>

namespace DCLF
{
	/**
	 * @brief The null descriptors a port binds for inputs a frame does not have. They read zero and have zero size. Each has the
	 * dimension the shader declares, since D3D12 null views have one (GpuTextures::NullBinding). They live as long as this does.
	 */
	class NullTextures
	{
	public:
		using Kind = org::runtime::NullViewKind;

		/** @param a_port The port's name, for a null that cannot be made, which is fatal. */
		explicit NullTextures(std::string_view a_port) :
			port(a_port) {}

		/** @brief The heap index of a_kind's null, made on its first use. Render thread. */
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
