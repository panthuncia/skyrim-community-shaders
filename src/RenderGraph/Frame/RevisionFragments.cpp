// The frame revision's fragment source: the fragments it posts, held for the revision in preparation or adopted alone.
#include "RenderGraph/Frame/RevisionInternal.h"
#include "Snapshot/Holders.h"

#include <OpenRenderGraph/Host/GraphHostClass.h>

namespace RenderGraph::Frame::Revision
{
	namespace
	{
		bool IsSourceSegment(const Coordinator& a_coordinator, std::uint32_t a_segment)
		{
			return a_coordinator.source && std::ranges::contains(a_coordinator.source->source.segments, a_segment);
		}
	}

	namespace detail
	{
		/** @brief For an epoch that is not a CS stage. */
		std::string EpochText(std::uint32_t a_epoch)
		{
			using Segment = RenderGraphRuntime::Segment;
			const auto& coordinator = GetCoordinator();
			for (std::uint32_t s = 0; s < static_cast<std::uint32_t>(Segment::Count); ++s)
				if (RenderGraphRuntime::EpochOf(static_cast<Segment>(s)) == a_epoch)
					return IsSourceSegment(coordinator, s) ? fmt::format("{} epoch {} (segment {})", coordinator.source->source.name, a_epoch, s) :
					                                         fmt::format("epoch {} (segment {})", a_epoch, s);
			return fmt::format("epoch {}", a_epoch);
		}

		/** @brief A revision with one of the source's epochs in its closure has the source as a member. */
		void NoteSourceMember(const Coordinator& a_coordinator, PreparedRevision& a_revision)
		{
			if (!a_coordinator.source)
				return;
			for (const auto segment : a_coordinator.source->source.segments)
				if (std::ranges::contains(a_revision.others, RenderGraphRuntime::EpochOf(static_cast<RenderGraphRuntime::Segment>(segment))))
					a_revision.sourceMember = true;
		}
	}

	namespace
	{
		/** @brief Fragments with builds, reshapes and staged builds exist only while the graph runs. a_what names the caller. */
		org::GraphHost& RequireHost(std::string_view a_what)
		{
			auto* host = RenderGraphRuntime::Get().Host();
			if (!host)
				RenderGraph::Fatal("frame revision", fmt::format("{}: the graph host is gone", a_what));
			return *host;
		}
	}

	namespace detail
	{
		RenderGraph::BuildManager& RequireBuilds(std::string_view a_what)
		{
			auto* manager = RenderGraphRuntime::Get().Builds();
			if (!manager)
				RenderGraph::Fatal("frame revision", fmt::format("{}: the build manager is gone", a_what));
			return *manager;
		}
	}

	namespace
	{
		/** @brief Hands a fragment that is not adopted back to its source. */
		void DropFragment(Coordinator& a_coordinator, Fragment a_fragment, FragmentDrop a_why, std::string_view a_text,
			std::span<const std::uint32_t> a_epochs = {})
		{
			{
				const std::lock_guard lock(a_coordinator.statsMutex);
				++a_coordinator.window.fragmentsDropped[static_cast<std::size_t>(a_why)];
				++a_coordinator.session.fragmentsDropped[static_cast<std::size_t>(a_why)];
			}
			a_coordinator.source->source.drop(a_fragment.value, a_why, a_text, a_epochs);
		}
	}

	namespace
	{
		/** @brief Hands a_fragment to the source's stale path when its stamp is no longer the source's. Returns whether it did. */
		bool HandStale(const FragmentSource& a_source, std::optional<Fragment>& a_fragment)
		{
			if (!a_fragment || !a_source.current || a_source.current(a_fragment->stamp))
				return false;
			auto stale = std::move(*a_fragment);
			a_fragment.reset();
			if (a_source.stale)
				a_source.stale(std::move(stale));
			return true;
		}
	}

	namespace detail
	{
		/** @brief Holds a fragment recorded against the revision in preparation for its adoption. Any other is returned, to be adopted alone
		*  or dropped. */
		std::optional<Fragment> TakePosted(Coordinator& a_coordinator, std::optional<Fragment> a_fragment)
		{
			auto& state = *a_coordinator.source;
			auto fragment = std::move(a_fragment);
			if (!fragment || HandStale(state.source, fragment))
				return std::nullopt;
			if (state.source.taken)
				state.source.taken(fragment->value);
			const auto* preparing = a_coordinator.preparing.get();
			const bool member = preparing && preparing->sourceMember;
			if (fragment->frameVersions == kAnyFrameVersions || !member || fragment->frameVersions != preparing->serial) {
				// It is on other versions while a revision waits for this source.
				if (fragment->frameVersions != kAnyFrameVersions && member)
					state.watch.NoteMiss(fmt::format("fragment {} names the versions of revision {}, and revision {} waits", fragment->serial,
						fragment->frameVersions, preparing->serial));
				return fragment;
			}
			if (state.held)
				DropFragment(a_coordinator, std::move(*state.held), FragmentDrop::Superseded, "a newer fragment was recorded for the same revision");
			state.held = std::move(fragment);
			return std::nullopt;
		}
	}

	namespace
	{
		/**
		* @brief Whether every build the fragment was recorded on is attached or staged. a_staged gets the staged ones, which attach with it. An
		* outdated staged build (GraphHost::StagedOutdated) goes to a_outdated, and its replacement is still to come.
		*/
		bool FragmentBuildsReady(const Fragment& a_fragment, std::vector<std::uint32_t>& a_staged, std::string& a_why,
			std::vector<std::uint32_t>* a_outdated = nullptr)
		{
			a_staged.clear();
			if (a_fragment.builds.empty())
				return true;
			auto* host = &RequireHost("a fragment's builds");
			for (const auto& [epoch, generation] : a_fragment.builds) {
				const std::uint64_t attached = host->BuildGeneration(epoch);
				if (generation == attached)
					continue;
				const std::uint64_t staged = host->StagedGeneration(epoch);
				if (generation != 0 && generation == staged) {
					if (host->StagedOutdated(epoch)) {
						a_why = fmt::format("{}'s staged build {} was made before the epoch's configuration changed", EpochText(epoch), staged);
						if (a_outdated)
							a_outdated->push_back(epoch);
						return false;
					}
					if (std::ranges::find(a_staged, epoch) == a_staged.end())
						a_staged.push_back(epoch);
					continue;
				}
				a_why = fmt::format("{} was recorded on build {}, and its attached build is {}, its staged one {}", EpochText(epoch), generation, attached, staged);
				return false;
			}
			return true;
		}
	}

	namespace detail
	{
		/** @brief The epochs whose graphs declare a slot that gets a new slice count. */
		std::vector<std::uint32_t> ReshapeClosure(const PreparedRevision& a_revision)
		{
			if (a_revision.reshapes.empty())
				return {};
			auto* host = &RequireHost("a revision's reshapes");
			std::vector<const org::IVersionedResource*> slots;
			for (const auto& [slot, slices] : a_revision.reshapes)
				slots.push_back(slot.get());
			return host->EpochsDeclaring(slots);
		}
	}

	namespace
	{
		/** @brief Whether the fragment would attach a staged build made for a_revision's slice counts or layout, which attaches only with
		*  that revision. */
		bool TouchesReshape(const PreparedRevision& a_revision, const Fragment& a_fragment)
		{
			if (a_revision.reshapes.empty() && !a_revision.layout)
				return false;
			std::vector<std::uint32_t> staged;
			std::string why;
			if (!FragmentBuildsReady(a_fragment, staged, why) || staged.empty())
				return false;
			const auto closure = a_revision.layout ? a_revision.reshapeEpochs : ReshapeClosure(a_revision);
			return std::ranges::any_of(staged, [&](std::uint32_t a_epoch) { return std::ranges::find(closure, a_epoch) != closure.end(); });
		}
	}

	namespace detail
	{
		/** @brief Whether the fragment is on the staged builds of a_revision's reshape epochs, where one is staged. */
		bool FragmentOnReshapeBuilds(const PreparedRevision& a_revision, const Fragment& a_fragment)
		{
			if (a_fragment.builds.empty())
				return true;
			auto* host = &RequireHost("a fragment's reshape builds");
			for (const auto& [epoch, build] : a_fragment.builds) {
				if (std::ranges::find(a_revision.reshapeEpochs, epoch) == a_revision.reshapeEpochs.end())
					continue;
				const std::uint64_t staged = host->StagedGeneration(epoch);
				if (staged && build != staged)
					return false;
			}
			return true;
		}

		/**
		* @brief Attaches the layout's staged builds, its stages' and its held fragment's as one set, and the host switches to the layout. On false
		* nothing attached. Inside the adoption point.
		*/
		bool AttachLayoutBuilds(Coordinator& a_coordinator, PreparedRevision& a_revision, std::string& a_why)
		{
			auto& host = RequireHost("a frame placement's staged builds");
			std::vector<std::uint32_t> epochs;
			const auto add = [&](std::span<const std::uint32_t> a_epochs) {
				for (const auto epoch : a_epochs)
					if (host.StagedGeneration(epoch) && std::ranges::find(epochs, epoch) == epochs.end())
						epochs.push_back(epoch);
			};
			add(a_revision.reshapeEpochs);
			if (a_revision.recordings)
				add(FrameAnchors::RevisionStagedEpochs(*a_revision.recordings));
			if (a_revision.sourceMember && a_coordinator.source->held) {
				std::vector<std::uint32_t> staged;
				if (!FragmentBuildsReady(*a_coordinator.source->held, staged, a_why))
					return false;
				add(staged);
			}
			const Boundary::Caller caller("revision");
			a_why = RequireBuilds("a frame placement's staged builds").AttachStaged(epochs);
			a_revision.buildsAttached = a_why.empty();
			return a_revision.buildsAttached;
		}

		/** @brief Attaches the staged builds a_fragment was recorded on, or drops it and returns false. Inside the adoption point. */
		bool AttachFragmentBuilds(Coordinator& a_coordinator, Fragment& a_fragment)
		{
			std::vector<std::uint32_t> staged;
			std::vector<std::uint32_t> outdated;
			std::string why;
			if (!FragmentBuildsReady(a_fragment, staged, why, &outdated)) {
				DropFragment(a_coordinator, std::move(a_fragment), FragmentDrop::BuildReplaced, why, outdated);
				return false;
			}
			if (staged.empty())
				return true;
			const Boundary::Caller caller("fragment source");
			// The source stops the game then. Nothing of the revision was adopted yet.
			if (const auto refused = RequireBuilds("a fragment's staged builds").AttachStaged(staged); !refused.empty()) {
				DropFragment(a_coordinator, std::move(a_fragment), FragmentDrop::Refused, refused, staged);
				return false;
			}
			return true;
		}

		/** @brief Its builds are attached. Inside the adoption point. */
		void InstallFragment(const Coordinator& a_coordinator, const Fragment& a_fragment)
		{
			const Boundary::Caller caller("fragment source");
			a_coordinator.source->source.adopt(a_fragment.value);
		}

		/** @brief Adopts a fragment on the adopted frame versions without a revision, or drops it. Inside the adoption point. */
		void AdoptAlone(Coordinator& a_coordinator, std::optional<Fragment>& a_fragment)
		{
			if (!a_fragment)
				return;
			const auto& state = *a_coordinator.source;
			auto fragment = std::move(*a_fragment);
			a_fragment.reset();
			if (fragment.frameVersions != kAnyFrameVersions && fragment.frameVersions != state.adoptedVersions) {
				const auto text = fmt::format("its recordings name the frame versions of revision {}, and the frame runs those of revision {}", fragment.frameVersions,
					state.adoptedVersions);
				DropFragment(a_coordinator, std::move(fragment), FragmentDrop::Stale, text);
				return;
			}
			if (const auto* preparing = a_coordinator.preparing.get(); preparing && TouchesReshape(*preparing, fragment)) {
				DropFragment(a_coordinator, std::move(fragment), FragmentDrop::Superseded,
					"its staged builds are for a new slice count, which attach with their frame revision");
				return;
			}
			if (!AttachFragmentBuilds(a_coordinator, fragment))
				return;
			InstallFragment(a_coordinator, fragment);
			const std::lock_guard lock(a_coordinator.statsMutex);
			++a_coordinator.window.fragmentsAlone;
			++a_coordinator.session.fragmentsAlone;
		}

		/** @brief Whether every build the fragment was recorded on pins pipeline generation a_generation or a newer one. */
		bool FragmentPinned(const Fragment& a_fragment, std::uint64_t a_generation)
		{
			if (a_fragment.builds.empty())
				return true;
			auto* host = &RequireHost("a fragment's pipeline pins");
			for (const auto& [epoch, build] : a_fragment.builds) {
				// Without a graph the epoch binds no pipeline.
				if (!host->Graph(epoch))
					continue;
				if (PipelineVersions::BuildPin(*host, epoch, build) < a_generation)
					return false;
			}
			return true;
		}

		void DropHeldFragment(Coordinator& a_coordinator, std::string_view a_why)
		{
			if (!a_coordinator.source || !a_coordinator.source->held)
				return;
			auto held = std::move(*a_coordinator.source->held);
			a_coordinator.source->held.reset();
			DropFragment(a_coordinator, std::move(held), FragmentDrop::Superseded, a_why);
		}
	}

	void RegisterFragmentSource(FragmentSource a_source)
	{
		auto& coordinator = GetCoordinator();
		if (coordinator.source)
			RenderGraph::Fatal("frame revision", fmt::format("a second fragment source ({})", a_source.name));
		if (!a_source.adopt || !a_source.drop)
			RenderGraph::Fatal("frame revision", fmt::format("the fragment source {} has no adopt or drop", a_source.name));
		logger::info(
			"[ORG] frame revision: fragment source {} registered for segments [{}]; a revision with its epochs adopts its fragment recorded "
			"against it",
			a_source.name, fmt::format("{}", fmt::join(a_source.segments, ",")));
		coordinator.source = std::make_unique<SourceState>(std::move(a_source));
	}

	std::vector<std::uint32_t> FragmentSegments()
	{
		const auto& source = GetCoordinator().source;
		return source ? source->source.segments : std::vector<std::uint32_t>{};
	}

	const char* FragmentSegmentLabel(std::uint32_t a_segment, bool a_inputs)
	{
		const auto& coordinator = GetCoordinator();
		if (!coordinator.source)
			return nullptr;
		const auto& segments = coordinator.source->source.segments;
		const auto& labels = coordinator.source->source.labels;
		for (std::size_t i = 0; i < segments.size() && i < labels.size(); ++i)
			if (segments[i] == a_segment) {
				const auto& label = a_inputs ? labels[i].second : labels[i].first;
				return label.empty() ? nullptr : label.c_str();
			}
		return nullptr;
	}

	void FragmentFrameStart(std::uint64_t a_frame)
	{
		if (const auto& source = GetCoordinator().source; source && source->source.frameStart)
			source->source.frameStart(a_frame);
	}

	bool FragmentsDrawWorld()
	{
		const auto& source = GetCoordinator().source;
		return source && source->source.drawsWorld && source->source.drawsWorld();
	}

	namespace
	{
		/** @brief a_what names the caller. */
		SourceState& RequireSource(std::string_view a_what)
		{
			const auto& source = GetCoordinator().source;
			if (!source)
				RenderGraph::Fatal("frame revision", fmt::format("{} with no fragment source registered", a_what));
			return *source;
		}
	}

	FragmentVersions NextFragmentVersions()
	{
		const auto& coordinator = GetCoordinator();
		if (!coordinator.source)
			return {};
		// A member revision that changes no version, such as a shader reload, names the adopted ones under its serial.
		if (const auto& preparing = coordinator.preparing; preparing && preparing->sourceMember)
			return { preparing->serial, preparing->versionSet, preparing->variables };
		return { coordinator.source->adoptedVersions, nullptr, Vars::Lane::Adopted() };
	}

	void PublishFragment(Fragment a_fragment)
	{
		auto& state = RequireSource("a fragment was published");
		auto posted = std::make_unique<Fragment>(std::move(a_fragment));
		auto* const mine = posted.get();
		const std::uint64_t stamp = mine->stamp;
		state.posted.Post(std::move(posted));
		// Published, then checked: an end of the source that came first is seen here, and one that comes later takes the fragment. The source has
		// one poster, so only its own fragment is taken back.
		if (state.source.current && !state.source.current(stamp)) {
			Fragment* expected = mine;
			if (state.posted.slot.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
				std::unique_ptr<Fragment> back(mine);
				if (state.source.stale)
					state.source.stale(std::move(*back));
			}
		}
	}

	std::optional<Fragment> TakePostedFragment()
	{
		auto& state = RequireSource("a fragment was taken");
		auto posted = state.posted.Take();
		std::optional<Fragment> taken = posted ? std::optional<Fragment>(std::move(*posted)) : std::nullopt;
		HandStale(state.source, taken);
		return taken;
	}

	bool FragmentPosted()
	{
		const auto& source = GetCoordinator().source;
		return source && source->posted.slot.load(std::memory_order_acquire) != nullptr;
	}

	bool ReturnPostedFragment(Fragment a_fragment)
	{
		auto& state = RequireSource("a fragment was returned");
		auto returned = std::make_unique<Fragment>(std::move(a_fragment));
		Fragment* empty = nullptr;
		if (!state.posted.slot.compare_exchange_strong(empty, returned.get(), std::memory_order_acq_rel))
			return false;
		returned.release();
		return true;
	}

	namespace
	{
		[[maybe_unused]] const bool g_revisionRetiringHolders = ::Snapshot::Holders::Register({ .name = "Revision.Retiring", .bound = ::Snapshot::Holders::Bound::Frame, .side = ::Snapshot::Holders::Side::Render, .count = [] {
																								   const auto& retiring = GetCoordinator().retiring;
																								   return ::Snapshot::Holders::Count{ .items = retiring.size(), .oldest = retiring.empty() ? 0 : retiring.front().first };
																							   },
			.watch = true,
			.holds = "a replaced revision kept until the frames that ran it are done" });
		[[maybe_unused]] const bool g_revisionReplacedHolders = ::Snapshot::Holders::Register({ .name = "Revision.ReplacedVersions", .bound = ::Snapshot::Holders::Bound::Frame, .side = ::Snapshot::Holders::Side::Render, .count = [] {
																								   ::Snapshot::Holders::Count count;
																								   for (const auto& version : GetCoordinator().replaced)
																									   if (!version.resource.expired()) {
																										   ++count.items;
																										   count.bytes += version.bytes;
																										   count.oldest = count.oldest ? std::min(count.oldest, version.replaced) : version.replaced;
																									   }
																								   return count;
																							   },
			.holds = "a GPU version an adoption replaced that something still holds" });
	}
}
