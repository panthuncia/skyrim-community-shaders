#pragma once

// Host copies of what the colour epoch built and drew, for the checks that read it on the CPU (CS_DCLF_PARITY).

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Render/Internal.h"

#include <Render/RunReadback.h>
#include <Render/RunRef.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace DCLF::Diagnostics
{
	struct CullLatchWritten;

	/**
	 * @brief Copies some buffers of the main resources to the host after every colour epoch of the GPU-driven graph. Nothing waits:
	 * a run's copy is read when its lease comes round again, inside the next colour commit that takes it.
	 *
	 * The buffers grow without a graph build. So the snapshot builder makes a readback for each size a revision names (Grow), before the
	 * revision is recorded. Both the recording and the commit find the readback by the sizes their revision names.
	 */
	class ColourCopies
	{
	public:
		/** @brief A buffer to copy. One with versions is copied as the revision names it. */
		struct Source
		{
			Draws::Versioned versioned;
			std::shared_ptr<org::Buffer> fixed;  // when it has no versions
		};
		using SourcesOf = std::vector<Source> (*)(const Draws::Resources&);
		/** @brief The readback for one set of sizes. */
		struct Set;
		/** @brief A colour run's copy. Its words are the epoch's of `stamp`. */
		struct Ticket
		{
			std::shared_ptr<const Set> set;
			std::uint32_t lease = 0, region = 0, stamp = 0;
		};

		ColourCopies(std::string a_name, SourcesOf a_sources) :
			name(std::move(a_name)), sources(a_sources) {}
		ColourCopies(const ColourCopies&) = delete;
		ColourCopies& operator=(const ColourCopies&) = delete;

		/** @brief Snapshot builder. Makes the readback for the sizes a_sealed names, if there is none yet. */
		void Grow(const Draws::Resources& a_resources, const Draws::NamedVersions& a_sealed);
		/** @brief Any thread. The readback for the sizes a_versions names, or null. */
		std::shared_ptr<const Set> SetFor(const Draws::Resources& a_resources, const Draws::NamedVersions& a_versions) const;
		/** @brief The graph build. The pass that makes the copies. */
		void AppendPass(const std::shared_ptr<Draws::Resources>& a_resources, std::uint32_t a_epoch, std::vector<org::ExternalPassDesc>& a_out) const;
		/** @brief Render thread, inside a colour commit. The copy the committed run will make. Empty when it makes none. */
		std::optional<Ticket> TicketOf(const org::RunRef& a_run, const CullLatchWritten& a_written) const;
		/**
		 * @brief Render thread, inside the next colour commit that takes the ticket's lease: the ticket's run is done then, and the
		 * committed one is not submitted yet. Calls a_read with each source's words. False if the region holds another epoch's words.
		 */
		static bool Read(const Ticket& a_ticket, const std::function<void(std::span<const std::span<const std::uint32_t>>)>& a_read);

	private:
		std::vector<std::uint64_t> SizesOf(const Draws::Resources& a_resources, const Draws::NamedVersions& a_versions) const;
		std::shared_ptr<const Set> Find(const std::vector<std::uint64_t>& a_sizes) const;

		struct Node
		{
			std::shared_ptr<const Set> set;
			const Node* next = nullptr;
		};

		std::string name;
		SourcesOf sources;
		// Only the snapshot builder adds, and nothing is removed, so any thread can walk it.
		std::atomic<const Node*> sets{ nullptr };
	};
}
