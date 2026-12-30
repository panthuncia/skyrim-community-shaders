#pragma once

#include "SceneRenderer/Api/AncestorValues.h"

#include <ankerl/unordered_dense.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace SceneRenderer::Extensions
{
	// Key node to value. The render thread posts a copy to the scene lane.
	using AncestorValueMap = ankerl::unordered_dense::map<const void*, std::int32_t>;
}

namespace SceneRenderer::Api
{
	class AncestorMapSink
	{
	public:
		explicit AncestorMapSink(Extensions::AncestorValueMap& a_out) :
			out(a_out) {}

		void Reserve(std::size_t a_count) { out.reserve(a_count); }
		// A node put twice keeps its first value.
		void Put(const void* a_node, std::int32_t a_value) { out.emplace(a_node, a_value); }

	private:
		Extensions::AncestorValueMap& out;
	};
}

namespace SceneRenderer::Extensions
{
	struct AncestorValueEntry
	{
		bool registered = false;
		std::string name;
		std::uint32_t recordWord = 0;
		std::int32_t none = -1;
		std::array<const void*, 2> ancestorRtti{};  // the key classes. A null entry is unused.
		Api::ClassifyInput whileOn = Api::ClassifyInput::Count;
		decltype(Api::AncestorValueContribution::generation) generation = nullptr;
		decltype(Api::AncestorValueContribution::fill) fill = nullptr;

		bool IsKey(const void* a_rtti) const { return a_rtti && (a_rtti == ancestorRtti[0] || a_rtti == ancestorRtti[1]); }
	};

	void ResolveAncestorValue(const Api::AncestorValueContribution& a_registered);
	// Null without a contribution.
	const AncestorValueEntry* AncestorValue();
	// Whether a contribution is registered and its whileOn input is on.
	bool AncestorValueOn();
}
