#pragma once

#include "RenderGraph/GraphResources.h"

#include <cstddef>
#include <memory>
#include <utility>

/** @brief A generated cloud map. The graph drops a map that no one holds. */
using CloudMap2D = std::shared_ptr<const GraphResources::Texture2D>;
using CloudMap3D = std::shared_ptr<const GraphResources::Texture3D>;

/** @brief A generated map or a file texture's view, which it holds. An empty one reads zero. */
struct CloudTexture
{
	std::shared_ptr<const GraphResources::Resource> map;
	winrt::com_ptr<ID3D11ShaderResourceView> file;

	CloudTexture() = default;
	CloudTexture(std::nullptr_t) {}
	CloudTexture(CloudMap2D a_map) :
		map(std::move(a_map)) {}
	CloudTexture(CloudMap3D a_map) :
		map(std::move(a_map)) {}
	CloudTexture(ID3D11ShaderResourceView* a_file) { file.copy_from(a_file); }

	explicit operator bool() const { return map || file; }
	bool operator==(const CloudTexture& a_other) const { return map == a_other.map && file.get() == a_other.file.get(); }
};
