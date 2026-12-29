#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace org
{
	class Buffer;
}

/** @brief Parts of GPU buffers copied to host memory, for diagnostics. Nothing waits: the copy goes behind the frame's work, and Done is
*  asked each Present. */
namespace RenderGraph
{
	class HostCopy
	{
	public:
		struct Part
		{
			std::shared_ptr<org::Buffer> from;
			std::uint64_t offset = 0, bytes = 0;
		};

		/** @brief Why copies can't be submitted, or null. Any thread. */
		static const char* Unavailable();

		/** @brief a_keep lives until the GPU is done. Throws when Unavailable, when a part runs past its buffer or a resource cannot be made.
		*  Render thread. */
		static std::shared_ptr<HostCopy> Submit(std::string_view a_label, std::vector<Part> a_parts, std::shared_ptr<const void> a_keep = {});

		/** @brief Any thread. */
		bool Done() const;

		/** @brief Once Done, on one thread at a time. The bytes live as long as this. */
		std::span<const std::byte> Bytes(std::size_t a_part) const;
		std::uint64_t Size() const { return size; }

		HostCopy(const HostCopy&) = delete;
		HostCopy& operator=(const HostCopy&) = delete;
		~HostCopy();

	private:
		HostCopy() = default;
		struct Gpu;
		void Make(std::uint64_t a_bytes);
		std::byte* Map() const;

		std::unique_ptr<Gpu> gpu;
		std::vector<std::uint64_t> offsets, sizes;
		mutable std::byte* mapped = nullptr;
		std::uint64_t size = 0;
	};
}
