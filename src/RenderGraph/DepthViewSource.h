#pragma once

#include "RenderGraph/FrameAnchors.h"

#include <winrt/base.h>

#include <cstdint>

struct ID3D11ShaderResourceView;

namespace RenderGraph
{
	/**
	* @brief A depth view a pass reads, in a form a client's key can hold. Find it at Prepass with Of() and observe it; Resolve() it in the
	* key, inside the adoption point. Render thread.
	*/
	struct DepthViewSource
	{
		std::uint32_t engineDepth = UINT32_MAX;          // UINT32_MAX for none
		winrt::com_ptr<ID3D11ShaderResourceView> other;  // a view that is no engine target

		explicit operator bool() const { return engineDepth != UINT32_MAX || other; }
		bool operator==(const DepthViewSource& a_other) const { return engineDepth == a_other.engineDepth && other.get() == a_other.other.get(); }

		/** @brief A view the target set does not know is compared with the engine's depth targets by what they wrap. Empty for null. */
		static DepthViewSource Of(ID3D11ShaderResourceView* a_view);

		/** @brief The engine target's slot, or the view imported as a_id. Null when empty. */
		FrameAnchors::Texture Resolve(const char* a_id) const;
	};
}
