#pragma once

// The extension registry: what features registered at install. In this folder, a Resolve* function runs on the main thread at the end of
// InstallFeatures, before DCLF's threads exist, and unless a comment says otherwise any thread may read the result after that.

#include "SceneRenderer/Api/Epochs.h"
#include "SceneRenderer/Api/Feature.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace SceneRenderer::Extensions
{
	// Main thread, once, before DCLF's threads start. Every feature's install, then every integration's, then the resolutions. The frame
	// schedule is checked last, against Core's passes and the registered ones.
	void InstallFeatures(std::span<const Api::Feature> a_features, std::span<const Api::Feature> a_integrations, const Api::FrameSchedule& a_schedule);
	// Main thread, once, before DCLF's own engine hooks and observers install.
	void InstallEarlyHooks(std::span<const Api::Feature> a_features);
	// Main thread, before any DCLF hook is written. Conflicts land in HookSites::Conflicts().
	void PreflightFeatures(std::span<const Api::Feature> a_features);
	// The frame's epoch order as RenderGraphRuntime::Segment values, also the async order, and its revision-driven subset.
	struct FrameOrders
	{
		std::vector<std::uint32_t> epochOrder, revisionEpochs;
	};
	// Main thread, after InstallFeatures. For RenderGraphRuntime::ConfigureFrame, before the runtime initializes.
	const FrameOrders& ScheduledFrameOrders();

	struct FrameRowSetEntry
	{
		std::string name;
		std::uint32_t stride = 0;
		bool perRender = false;
		bool gpuWritten = false;
		decltype(Api::FrameRowSet::frameStart) frameStart = nullptr;
		decltype(Api::FrameRowSet::kick) kick = nullptr;
		decltype(Api::FrameRowSet::sample) sample = nullptr;
		decltype(Api::FrameRowSet::send) send = nullptr;
		decltype(Api::FrameRowSet::require) require = nullptr;
		decltype(Api::FrameRowSet::postRows) postRows = nullptr;
		bool startsCulls = false;
	};
	struct PayloadProductEntry
	{
		std::string name;
		decltype(Api::PayloadProduct::build) build = nullptr;
		decltype(Api::PayloadProduct::install) install = nullptr;
	};
	// Words all scene resources may post with the revision inputs. Grow it before registering more.
	inline constexpr std::uint32_t kSceneResourceInputWords = 12;
	// Its posted inputs sit at [firstInput, firstInput + inputWords).
	struct SceneResourcesEntry
	{
		std::string name;
		decltype(Api::SceneResources::setup) setup = nullptr;
		decltype(Api::SceneResources::registerGraph) registerGraph = nullptr;
		decltype(Api::SceneResources::require) require = nullptr;
		decltype(Api::SceneResources::fit) fit = nullptr;
		decltype(Api::SceneResources::postInputs) postInputs = nullptr;
		std::uint32_t firstInput = 0, inputWords = 0;
		decltype(Api::SceneResources::latched) latched = nullptr;
		decltype(Api::SceneResources::sealed) sealed = nullptr;
	};
	struct CommitHookEntry
	{
		std::string name;
		decltype(Api::CommitHook::commit) commit = nullptr;
	};
	struct FrameBindingEntry
	{
		std::string name;
		std::uint32_t textureRegister = ~0u;
		decltype(Api::FrameBinding::select) select = nullptr;
	};
	struct FrameConstantRowEntry
	{
		std::string name;
		std::uint32_t row = ~0u;
		decltype(Api::FrameConstantRow::sample) sample = nullptr;
	};
	struct FrameTextureEntry
	{
		std::string name;
		std::uint32_t textureRegister = ~0u;
		decltype(Api::FrameTexture::view) view = nullptr;                        // null means graphId names it, or the null texture
		bool faces = false;                                                      // the reflection faces read it
		decltype(Api::FrameTexture::graphResources) graphResources{};            // static strings. Empty ones are unused.
		decltype(Api::FrameTexture::facesGraphResources) facesGraphResources{};  // the same, read by the reflection faces in place of the above
		decltype(Api::FrameTexture::graphId) graphId = nullptr;                  // the id of graphResources the producer reads this commit
		decltype(Api::FrameTexture::standingGraphId) standingGraphId = nullptr;  // the main view's, when graphId answers none
		bool depth = false;                                                      // the depth commit fills it too
																				 // Whether the faces read ids of their own (per-epoch views).
		bool FacesOwnIds() const
		{
			for (const auto id : facesGraphResources)
				if (!id.empty())
					return true;
			return false;
		}
	};
	// A structured buffer whose contents the CPU gives.
	struct FrameDataEntry
	{
		std::string name;
		std::uint32_t textureRegister = ~0u;
		std::uint32_t stride = 0;
		std::uint32_t elements = 0;
		decltype(Api::FrameData::contents) contents = nullptr;
	};
	struct ReportLinesEntry
	{
		std::string name;
		Api::ReportPoint point = Api::ReportPoint::RenderThread;
		decltype(Api::ReportLines::lines) lines = nullptr;
		decltype(Api::ReportLines::text) text = nullptr;
		Api::CoordinatorComponentId component;
		decltype(Api::ReportLines::componentText) componentText = nullptr;
	};
	struct EngineChannelEntry
	{
		std::string name;
		Api::ChannelKind kind = Api::ChannelKind::Keys;
		Api::ChannelApply apply = Api::ChannelApply::AfterSwitches;
		Api::WakeSource wake = Api::WakeSource::None;
		bool namesKeys = false;
		decltype(Api::EngineChannel::drain) drain = nullptr;
		decltype(Api::EngineChannel::push) push = nullptr;
	};

	struct TableFamilyEntry
	{
		std::string name;
		decltype(Api::TableFamily::make) make = nullptr;
		decltype(Api::TableFamily::assign) assign = nullptr;
		decltype(Api::TableFamily::assignRow) assignRow = nullptr;
		decltype(Api::TableFamily::clear) clear = nullptr;
		decltype(Api::TableFamily::recycle) recycle = nullptr;
		std::uint32_t rowsEnd = ~0u, recordWord = ~0u;
		std::uint32_t recordShift = 0, recordBias = 0;
		bool recordTag = true, journaled = false;
		decltype(Api::TableFamily::rows) rows = nullptr;
	};
	struct CoordinatorComponentEntry
	{
		std::string name;
		decltype(Api::CoordinatorComponent::make) make = nullptr;
		Api::CoordinatorComponent::Slots slots;
		Api::CoordinatorComponent::Residency residency;
		Api::CoordinatorComponent::Accumulate accumulate;
		Api::CoordinatorComponent::Walk walk;
		Api::CoordinatorComponent::Retirement retirement;
		Api::CoordinatorComponent::EntryClassHooks entryClass;
		Api::CoordinatorComponent::Events events;
		Api::CoordinatorComponent::Commit commit;
		Api::CoordinatorComponent::Adoption adoption;
	};
	struct ShadingContributionEntry
	{
		std::string name;
		std::uint64_t propertyFlags = 0;
		decltype(Api::ShadingContribution::derive) derive = nullptr;
		std::uint32_t objectFlags = 0, blockWords = 0;
		std::span<const Api::ShadingVariable> vsVariables;
	};
	// Its floats are FrameGlobals::features[first, first + floats).
	struct FrameGlobalsEntry
	{
		std::string name;
		std::uint32_t first = 0, floats = 0;
		decltype(Api::FrameGlobalsContribution::capture) capture = nullptr;
	};

	// In registration order, where an index is the extension's id.
	std::span<const FrameRowSetEntry> RegisteredRowSets();
	std::span<const PayloadProductEntry> RegisteredProducts();
	std::span<const SceneResourcesEntry> RegisteredSceneResources();
	std::span<const CommitHookEntry> RegisteredCommitHooks();
	std::span<const FrameBindingEntry> RegisteredFrameBindings();
	// In ascending row order.
	std::span<const FrameConstantRowEntry> RegisteredFrameConstantRows();
	std::span<const FrameTextureEntry> RegisteredFrameTextures();
	std::span<const FrameDataEntry> RegisteredFrameData();
	std::span<const ReportLinesEntry> RegisteredReportLines();
	std::span<const Api::OwnedRootsObserver> RegisteredOwnedRootsObservers();
	std::span<const EngineChannelEntry> RegisteredEngineChannels();
	// At a fixed address, which the stubs load. The defaults never open and never veto.
	const Api::ShowVeto& RegisteredShowVeto();
	std::span<const TableFamilyEntry> RegisteredTableFamilies();
	std::span<const CoordinatorComponentEntry> RegisteredCoordinatorComponents();
	std::span<const ShadingContributionEntry> RegisteredShadingContributions();
	std::span<const FrameGlobalsEntry> RegisteredFrameGlobals();
}
