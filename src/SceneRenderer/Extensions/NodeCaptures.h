#pragma once

#include "SceneRenderer/Api/EngineEvents.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace RE
{
	class NiAVObject;
}

namespace SceneRenderer::Extensions
{
	struct NodeCaptureEntry
	{
		std::string name;
		const void* rtti = nullptr;
		decltype(Api::NodeCaptureContribution::capture) capture = nullptr;
	};

	// Fails for a missing field or a class another contribution has.
	void AddNodeCapture(std::string_view a_feature, const Api::NodeCaptureContribution& a_capture);
	// The contribution of exactly the class a_rtti, or null.
	const NodeCaptureEntry* NodeCaptureOf(const void* a_rtti);

	// Reports a feature's own store to a_node's fields. Call on the storing thread after the store. Null is ignored.
	void PushNodeUpdate(const RE::NiAVObject* a_node, std::uint32_t a_fields);
}
