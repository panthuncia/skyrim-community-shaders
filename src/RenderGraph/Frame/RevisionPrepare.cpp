// The frame revision's inputs, its start, and the lane that makes its versions off the render thread.
#include "RenderGraph/Frame/RevisionInternal.h"
#include "RenderGraph/MemoryWait.h"

#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <OpenRenderGraph/Host/HostAccess.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Runtime/IUploadService.h>

namespace RenderGraph::Frame::Revision
{
	namespace detail
	{
		std::vector<const org::IVersionedResource*> ChangedSlots(const PreparedRevision& a_revision, std::vector<std::shared_ptr<org::VersionedBuffer>>& a_held)
		{
			std::vector<const org::IVersionedResource*> slots;
			for (const auto& version : a_revision.versions)
				slots.push_back(version.slot.get());
			for (const auto& texture : a_revision.published)
				slots.push_back(texture.get());
			if (a_revision.buffers)
				for (const auto& entry : a_revision.buffers->buffers)
					if (auto buffer = entry.buffer.lock()) {
						slots.push_back(buffer.get());
						a_held.push_back(std::move(buffer));
					}
			return slots;
		}
	}

	namespace
	{
		/**
		* @brief Makes the buffers' versions and queues their uploads. The fragment resolves once every upload is done, and fails when one is
		* cancelled. A declared buffer has no upload: its passes write it before they read it.
		*/
		void MakeBufferVersions(PreparedRevision& a_job)
		{
			std::vector<RevisionBuffer> entries;
			std::vector<std::shared_ptr<org::TrackedUploadTicket>> tickets;
			for (auto& input : a_job.bufferRequests) {
				auto buffer = input.buffer.lock();
				if (!buffer)
					continue;
				RevisionBuffer entry{ .key = buffer->Key(), .buffer = buffer, .elements = input.elements, .payload = std::move(input.payload), .bytes = std::move(input.bytes), .twinAlive = input.twinAlive, .twin = input.twin };
				entry.version = WithMemory("a buffer of the frame revision", MemoryNeed::Must, [&] { return buffer->MakeStructured(input.elements, a_job.keepsSlots); });
				entry.name = entry.version->buffer ? entry.version->buffer->GetName() : std::string("a buffer");
				if (!entry.bytes) {
					entries.push_back(std::move(entry));
					continue;
				}
				if (!a_job.uploads)
					throw std::runtime_error(fmt::format("{} has no uploader", entry.name));
				const org::StreamingUploadSegment segment{ entry.bytes->data(), entry.bytes->size() };
				// No queue reads the version before a revision adopts it, after this copy.
				auto ticket = a_job.uploads->QueueTrackedStreamingUploadSegments({ &segment, 1 }, segment.size,
					org::WorkerOwnedDestination{ entry.version->buffer, org::WorkerOwnedDestination::Ownership::PendingVersion });
				if (!ticket)
					throw std::runtime_error(fmt::format("the uploader refused {}", entry.name));
				tickets.push_back(std::move(ticket));
				entries.push_back(std::move(entry));
			}
			a_job.bufferRequests.clear();
			if (entries.empty())
				return;
			auto buffers = std::make_shared<const RevisionBuffers>(std::move(entries));
			auto fragment = std::make_shared<org::async::RevisionFragment>();
			a_job.buffers = buffers;
			a_job.buffersFragment = fragment;
			if (tickets.empty()) {
				(void)fragment->Resolve(std::move(buffers));
				return;
			}
			const auto ready = org::services::TokenForTickets(std::move(tickets));
			// Weak references, so it ends no cycle.
			ready->subscribe([weakReady = std::weak_ptr<const org::async::GpuSubmissionSet>(ready), weakFragment = std::weak_ptr(fragment),
								 weakBuffers = std::weak_ptr<const RevisionBuffers>(buffers)] {
				const auto token = weakReady.lock();
				const auto settling = weakFragment.lock();
				if (!token || !settling || settling->GetState() != org::async::RevisionFragment::State::Pending)
					return;
				if (token->Failed())
					settling->Fail(std::make_exception_ptr(std::runtime_error("its upload was cancelled: " + token->Failure())));
				else if (token->Complete())
					if (auto value = weakBuffers.lock())
						settling->Resolve(std::move(value));
			});
			// Lives as long as the revision, so its notifications reach the fragment.
			a_job.bufferTickets = ready;
		}

		/** @brief The lane's work, never on the render thread. */
		void DrainRevisionLane()
		{
			auto& coordinator = GetCoordinator();
			const auto posted = coordinator.laneJob.Take();
			if (!posted)
				return;
			std::shared_ptr<PreparedRevision> job = std::move(*posted);
			if (!job)
				return;
			ZoneScopedN("CS.Frame.Revision.Prepare");
			const auto start = std::chrono::steady_clock::now();
			try {
				std::vector<org::services::TextureVersionRequest> requests;
				requests.reserve(job->plans.size());
				for (const auto& plan : job->plans) {
					auto prepared = GraphResources::Resource::Prepare(*plan);
					org::services::TextureVersionRequest request;
					request.slot = prepared.slot;
					request.image = prepared.resource;
					request.extent = { prepared.extent[0], prepared.extent[1], prepared.extent[2] };
					// Its birth (Frame/Birth.h).
					switch (prepared.contents) {
					case GraphResources::Contents::Zero:
						request.contents = org::services::TextureContents::Zero;
						break;
					case GraphResources::Contents::Value:
						request.contents = org::services::TextureContents::Value;
						request.value = prepared.value;
						request.valueFormat = rhi::helpers::ToRHI(prepared.valueFormat);
						break;
					case GraphResources::Contents::Fill:
						request.contents = org::services::TextureContents::Fill;
						request.fill = prepared.fill;
						break;
					default:
						request.contents = org::services::TextureContents::Undefined;
						break;
					}
					request.owner = prepared.exported;
					requests.push_back(std::move(request));
					job->versions.push_back(std::move(prepared));
				}
				// Their passes write them once adopted, so nothing fills them.
				for (const auto& input : job->textureRequests) {
					auto texture = input.texture.lock();
					if (!texture)
						continue;
					org::services::TextureVersionRequest request;
					request.slot = texture;
					request.image = input.image;
					request.contents = org::services::TextureContents::Undefined;
					request.owner = input.owner;
					requests.push_back(std::move(request));
					job->publishedNames.push_back(input.image->GetName());
					job->published.push_back(std::move(texture));
				}
				if (!requests.empty())
					job->made = std::make_shared<const org::services::TextureVersionsMade>(org::services::MakeTextureVersions(requests, job->uploads));
				MakeBufferVersions(*job);
				std::vector<std::shared_ptr<org::VersionedBuffer>> held;
				const auto slots = ChangedSlots(*job, held);
				job->closure = job->host->EpochsDeclaring(slots);
			} catch (const std::exception& e) {
				job->error = e.what();
			}
			job->milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			job->done.store(true, std::memory_order_release);
		}

		org::async::SerializedTaskPump& RevisionLane()
		{
			static auto& lane = MakeLane({ "CS frame revision", Executor::Preparation, org::async::TaskDispatch::Controlled }, [] { DrainRevisionLane(); });
			return lane;
		}
	}

	namespace detail
	{
		/** @brief Misses before a new input are not starvation. */
		void NoteNewInput(Coordinator& a_coordinator)
		{
			a_coordinator.revisionWatch.NoteInput();
			if (a_coordinator.source)
				a_coordinator.source->watch.NoteInput();
		}

		/** @brief a_renew asks for a new version even at the current extent. */
		void OnExtent(GraphResources::Resource& a_twin, const Extent& a_extent, bool a_renew)
		{
			auto& coordinator = GetCoordinator();
			++coordinator.extentSerial;
			NoteNewInput(coordinator);
			// Another shape class is a declaration error.
			if (const auto why = a_twin.WhyNotPreparable(a_extent))
				RenderGraph::Fatal("frame revision", fmt::format("{} has no version at {}: {}", a_twin.Name(), ExtentText(a_extent), *why));
			const auto frame = FrameClock::BeginFrame();
			auto& input = coordinator.extents[&a_twin];
			const bool standing = input.twin == &a_twin && !input.alive.expired();
			// A renew that no revision served yet stands through a later extent.
			const std::uint64_t renew = a_renew ? ++coordinator.renewSerial : (standing ? input.renew : 0);
			input = { a_twin.Alive(), &a_twin, a_extent, standing ? input.frame : frame, renew };
		}

		/** @brief Latest wins. A buffer born Zero is uploaded as zeros, so its version is ready only once they are written. */
		void OnBufferElements(Coordinator& a_coordinator, GraphResources::StructuredBuffer& a_buffer, std::uint32_t a_elements, bool a_zero,
			std::uint64_t a_frame)
		{
			const auto& slot = a_buffer.BufferVersions();
			if (!slot)
				RenderGraph::Fatal("frame revision", fmt::format("{} has a new element count but no versions", a_buffer.Name()));
			auto zeros = a_zero ? std::make_shared<std::vector<std::byte>>(static_cast<std::size_t>(a_elements) * a_buffer.Stride()) : nullptr;
			const std::lock_guard lock(a_coordinator.bufferMutex);
			if (a_coordinator.bufferRequests.empty())
				a_coordinator.bufferFirstInput = a_frame;
			a_coordinator.bufferRequests[slot->Key()] = { slot, a_elements, std::move(zeros), nullptr, a_buffer.Alive(), &a_buffer };
		}
	}

	namespace
	{
		/** @brief Makes a_job the revision that adopts a frame placement: a new version of each texture it moves, and builds of each epoch it
		*  changes. */
		void PlanLayout(PreparedRevision& a_job, org::GraphHost& a_host, std::shared_ptr<const org::FramePlacementVersion> a_layout)
		{
			std::size_t unknown = 0;
			for (const auto& changed : a_layout->ChangedVersions(a_host.AdoptedFramePlacement().get())) {
				auto* twin = GraphResources::FindBySlot(changed.slotID);
				const auto extent = twin ? twin->CurrentExtent() : Extent{};
				auto plan = twin ? twin->PlanPrepare(extent, a_layout, a_job.keepsSlots) : nullptr;
				if (!plan) {
					// Its versions stay in memory of their own.
					if (changed.placed && unknown++ == 0)
						logger::info("[ORG] frame placement {}: {} has no twin that could make its version at its place", a_layout->Id(), changed.name);
					continue;
				}
				a_job.plans.push_back(std::move(plan));
				a_job.twins.push_back(twin);
				a_job.alive.push_back(twin->Alive());
				a_job.names.push_back(twin->Name());
				a_job.from.push_back(extent);
				a_job.to.push_back(extent);
				a_job.renews.push_back(0);
			}
			a_job.reshapeEpochs = a_host.BuildForPlacement(a_layout, fmt::format("frame placement {}", a_layout->Id()));
			logger::info("[ORG] frame placement {}: a frame revision makes {} textures at their new places and builds the graphs of epochs [{}] for it{}",
				a_layout->Id(), a_job.plans.size(), fmt::format("{}", fmt::join(a_job.reshapeEpochs, ", ")),
				unknown ? fmt::format("; {} others stay in memory of their own", unknown) : std::string());
			a_job.layout = std::move(a_layout);
		}

		/** @brief Whether the display or render size changes on a driver that needs the old descriptor slots kept
		*  (OpenRenderGraph/DriverWorkarounds.h). */
		bool KeepsSlots(const org::GraphHost& a_host, const org::services::VariableSnapshot* a_next)
		{
			if (!org::host::GetRuntime(a_host).KeepsSlotsAcrossSizeChange() || !a_next)
				return false;
			const auto& adopted = Vars::Lane::Adopted();
			if (!adopted)
				return false;
			return Vars::Lane::ValueIn(*a_next, Vars::DisplaySize()) != Vars::Lane::ValueIn(*adopted, Vars::DisplaySize()) ||
			       Vars::Lane::ValueIn(*a_next, Vars::RenderSize()) != Vars::Lane::ValueIn(*adopted, Vars::RenderSize());
		}

		/** @brief Starts the work outside the frame that the variable changes need. */
		void ProduceInputs(Coordinator& a_coordinator, PreparedRevision& a_job, const org::services::VariableSnapshot& a_values,
			const org::services::VariableSnapshot* a_started)
		{
			for (const auto index : Vars::Lane::ChangedVariables(a_values, a_started)) {
				InputProducer producer;
				{
					const std::lock_guard lock(a_coordinator.producerMutex);
					const auto it = a_coordinator.producers.find(a_values.Name(index));
					if (it == a_coordinator.producers.end())
						continue;
					producer = it->second;
				}
				auto wait = producer(a_values, a_job.serial);
				// This change needs no work outside the frame.
				if (!wait.poll) {
					if (wait.adopt)
						RenderGraph::Fatal("frame revision", fmt::format("revision {}'s producer of {} returned an adoption step with no wait", a_job.serial, a_values.Name(index)));
					continue;
				}
				a_job.pipelineGeneration = (std::max)(a_job.pipelineGeneration, wait.pipelineGeneration);
				a_job.inputWaits.push_back({ std::string(a_values.Name(index)), std::move(wait) });
			}
		}
	}

	namespace detail
	{
		/**
		* @brief How long the world draws before its first layout is adopted. Nothing tells that every graph the world runs has reported its use,
		* since some never run. Any value draws the same picture: too short costs one more revision, too long saves the memory later.
		*/
		constexpr std::chrono::seconds kFirstLayoutRest{ 2 };

		/** @brief The layout to adopt next, or null. One from the menu's or the loading screen's few stages would leave out the world's passes. */
		std::shared_ptr<const org::FramePlacementVersion> LayoutToAdopt(org::GraphHost& a_host)
		{
			static std::optional<std::chrono::steady_clock::time_point> s_firstWorld;
			static std::uint64_t s_beforeWorld = 0;
			if (!s_firstWorld) {
				if (!Driver::Current().sceneDraws)
					return nullptr;
				s_firstWorld = std::chrono::steady_clock::now();
				const auto latest = a_host.LatestFramePlacement();
				s_beforeWorld = latest ? latest->Id() : 0;
			}
			if (std::chrono::steady_clock::now() - *s_firstWorld < kFirstLayoutRest)
				return nullptr;
			auto proposed = a_host.ProposedFramePlacement();
			return proposed && proposed->Id() > s_beforeWorld ? proposed : nullptr;
		}

		/** @brief Hands the waiting inputs to the lane as the next revision. Only one is prepared at a time. */
		void StartPreparation(Coordinator& a_coordinator, std::uint64_t a_frame)
		{
			if (a_coordinator.preparing)
				return;
			// The programs the newest values need are built first (Frame/Declare.h, DeclareProgram).
			if (a_coordinator.variables && !(Declarations::ProgramsReady(*a_coordinator.variables) && Declarations::ClientsReady(*a_coordinator.variables)))
				return;
			// Null before the graph is up. A revision carries only variables then.
			auto* host = RenderGraphRuntime::Get().Host();
			// Most frames start nothing and keep the empty job for the next one.
			static std::shared_ptr<PreparedRevision> s_spare;
			auto job = s_spare ? std::move(s_spare) : std::make_shared<PreparedRevision>();
			job->firstInput = UINT64_MAX;
			job->keepsSlots = host && KeepsSlots(*host, a_coordinator.variables.get());
			if (host && a_coordinator.variables) {
				job->needs = std::exchange(a_coordinator.carriedNeeds, {});
				auto needs = Declarations::Evaluate(
					*a_coordinator.variables,
					[](GraphResources::Resource& a_twin, const std::array<unsigned int, 3>& a_extent, bool a_renew) {
						OnExtent(a_twin, Extent{ a_extent[0], a_extent[1], a_extent[2] }, a_renew);
					},
					[&a_coordinator, a_frame](GraphResources::StructuredBuffer& a_buffer, std::uint32_t a_elements, bool a_zero) {
						OnBufferElements(a_coordinator, a_buffer, a_elements, a_zero, a_frame);
					});
				for (auto& need : needs)
					job->needs.push_back(std::move(need));
			}
			if (host && !a_coordinator.extents.empty() && a_coordinator.plannedSerial != a_coordinator.extentSerial) {
				for (auto it = a_coordinator.extents.begin(); it != a_coordinator.extents.end();) {
					auto& [twin, input] = *it;
					if (input.alive.expired()) {
						it = a_coordinator.extents.erase(it);
						continue;
					}
					// A new slice count is a reshape (ORG array-size versions). So is taking back a pending one, since graphs may be staged for it.
					const bool array2D = dynamic_cast<GraphResources::Texture2D*>(twin) != nullptr;
					const auto& slot = twin->Versioned();
					const bool reshapePending = array2D && slot && slot->Reshaped();
					if (!input.renew && twin->CurrentExtent() == input.extent && !reshapePending) {
						it = a_coordinator.extents.erase(it);
						continue;
					}
					if (array2D && slot && (reshapePending || twin->CurrentExtent()[2] != input.extent[2]))
						job->reshapes.emplace_back(slot, input.extent[2]);
					auto plan = twin->PlanPrepare(input.extent, host->AdoptedFramePlacement(), job->keepsSlots);
					if (!plan)
						RenderGraph::Fatal("frame revision", fmt::format("{} has no version at {}: {}", twin->Name(), ExtentText(input.extent),
																 twin->WhyNotPreparable(input.extent).value_or("the plan could not be made")));
					job->plans.push_back(std::move(plan));
					job->twins.push_back(twin);
					job->alive.push_back(input.alive);
					job->names.push_back(twin->Name());
					job->from.push_back(twin->CurrentExtent());
					job->to.push_back(input.extent);
					job->renews.push_back(input.renew);
					job->firstInput = (std::min)(job->firstInput, input.frame);
					++it;
				}
				a_coordinator.plannedSerial = a_coordinator.extentSerial;
			}
			if (host) {
				const std::lock_guard lock(a_coordinator.bufferMutex);
				for (auto& [key, input] : std::exchange(a_coordinator.bufferRequests, {}))
					job->bufferRequests.push_back(std::move(input));
				if (!job->bufferRequests.empty())
					job->firstInput = (std::min)(job->firstInput, a_coordinator.bufferFirstInput);
			}
			if (host) {
				const std::lock_guard lock(a_coordinator.textureMutex);
				for (auto& [key, input] : std::exchange(a_coordinator.textureRequests, {}))
					job->textureRequests.push_back(std::move(input));
				if (!job->textureRequests.empty())
					job->firstInput = (std::min)(job->firstInput, a_coordinator.textureFirstInput);
			}
			const bool variablesChanged = a_coordinator.variables && a_coordinator.variables != a_coordinator.startedVariables;
			if (variablesChanged)
				job->firstInput = (std::min)(job->firstInput, a_coordinator.variablesFirstChange);
			// A new frame placement is never urgent.
			if (host && !variablesChanged && job->needs.empty() && job->plans.empty() && job->bufferRequests.empty() && job->textureRequests.empty())
				if (auto layout = LayoutToAdopt(*host)) {
					// It moves textures that the size change just made. Any other move takes new slots and waits for nothing.
					if (org::host::GetRuntime(*host).KeepsSlotsAcrossSizeChange() && a_coordinator.sizeMoves.Follows(layout->ContinuesBase()))
						job->keepsSlots = true;
					PlanLayout(*job, *host, std::move(layout));
				}
			const bool lane = !job->plans.empty() || !job->bufferRequests.empty() || !job->textureRequests.empty();
			if (!lane && !(host && FrameAnchors::StagedStages()) && !variablesChanged && job->needs.empty() && !job->layout) {
				s_spare = std::move(job);
				return;
			}
			if (job->firstInput == UINT64_MAX)
				job->firstInput = a_frame;
			if (variablesChanged)
				job->changedVariables = Vars::Lane::ChangedNames(*a_coordinator.variables, a_coordinator.startedVariables.get());
			job->serial = ++a_coordinator.serials;
			if (variablesChanged)
				ProduceInputs(a_coordinator, *job, *a_coordinator.variables, a_coordinator.startedVariables.get());
			job->variables = a_coordinator.variables;
			a_coordinator.startedVariables = a_coordinator.variables;
			job->planned = a_frame;
			job->host = host;
			a_coordinator.preparing = job;
			if (!lane) {
				// Only builds or variables.
				job->done.store(true, std::memory_order_release);
				return;
			}
			job->uploads = host->RetainUploads();
			a_coordinator.laneJob.Post(std::make_unique<std::shared_ptr<PreparedRevision>>(std::move(job)));
			if (!RevisionLane().Notify())
				RenderGraph::Fatal("frame revision", "the revision lane refused its work");
		}
	}

	void RegisterInputProducer(std::string_view a_variable, InputProducer a_producer)
	{
		auto& coordinator = GetCoordinator();
		const std::lock_guard lock(coordinator.producerMutex);
		if (!coordinator.producers.emplace(std::string(a_variable), std::move(a_producer)).second)
			RenderGraph::Fatal("frame revision", fmt::format("a second input producer for the variable {}", a_variable));
		logger::info("[ORG] frame revision: a revision that changes {} waits for its producer's input", a_variable);
	}

	void PublishBuffer(const std::shared_ptr<org::VersionedBuffer>& a_buffer, std::uint32_t a_elements, std::vector<std::byte> a_bytes,
		std::shared_ptr<const void> a_payload)
	{
		if (!a_buffer)
			RenderGraph::Fatal("frame revision", "a buffer was published without its slot");
		auto& coordinator = GetCoordinator();
		const auto frame = FrameClock::BeginFrame();
		const std::lock_guard lock(coordinator.bufferMutex);
		if (coordinator.bufferRequests.empty())
			coordinator.bufferFirstInput = frame;
		coordinator.bufferRequests[a_buffer->Key()] = { a_buffer, a_elements, std::make_shared<std::vector<std::byte>>(std::move(a_bytes)), std::move(a_payload) };
	}

	void PublishTexture(const std::shared_ptr<org::VersionedTexture>& a_texture, std::shared_ptr<org::GloballyIndexedResource> a_image,
		std::shared_ptr<const void> a_owner)
	{
		if (!a_texture || !a_image)
			RenderGraph::Fatal("frame revision", "a texture was published without its slot or its image");
		auto& coordinator = GetCoordinator();
		const auto frame = FrameClock::BeginFrame();
		const std::lock_guard lock(coordinator.textureMutex);
		if (coordinator.textureRequests.empty())
			coordinator.textureFirstInput = frame;
		coordinator.textureRequests[a_texture->Key()] = { a_texture, std::move(a_image), std::move(a_owner) };
	}
}
