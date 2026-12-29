#pragma once

// What the direct sites' files share: frame slots, cull dispatch and recording helpers. Sites.cpp owns the frame and the main depth,
// colour and forward sites. ShadowSite.cpp, ViewSites.cpp and Families.cpp hold the rest.

#include "SceneRenderer/Extensions/DrawFamilies.h"
#include "SceneRenderer/Render/Direct/Cull.h"
#include "SceneRenderer/Render/Direct/RecordLatch.h"
#include "SceneRenderer/Render/Direct/Recorder.h"
#include "SceneRenderer/Render/Direct/Sites.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"
#include "SceneRenderer/Render/Resources/IndexPool.h"

#include <rhi.h>

namespace org
{
	class Buffer;
}

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <ORGModuleServices/RecordingPools.h>
#include <Render/RunRef.h>
#include <Render/RunSlots.h>

namespace org
{
	class GloballyIndexedResource;
}

namespace SceneRenderer::Direct::detail
{
	using Clock = std::chrono::steady_clock;
	inline constexpr std::size_t kSites = static_cast<std::size_t>(Site::kCount);

	inline double MicrosecondsSince(Clock::time_point a_start)
	{
		return std::chrono::duration<double, std::micro>(Clock::now() - a_start).count();
	}

	template <class T>
	void Add(T& a_counter, T a_value)
	{
		std::atomic_ref<T>(a_counter).fetch_add(a_value, std::memory_order_relaxed);
	}

	/** @brief Whether two handles name one image. A resource gets a new one when frame placement or a defrag moves it. */
	inline bool SameImage(rhi::ResourceHandle a_left, rhi::ResourceHandle a_right)
	{
		return a_left.index == a_right.index && a_left.generation == a_right.generation;
	}

	/** @brief DCLF's own views of the main targets. */
	struct TargetViews
	{
		// Keys, and holds for as long as the views live: a Resources address can be reused, and a view of a released image draws into freed
		// memory.
		std::array<std::shared_ptr<org::GloballyIndexedResource>, Draws::kColorTargets> native{};
		std::shared_ptr<org::GloballyIndexedResource> nativeDepth, taaMask, refractionNormals;
		rhi::DescriptorHeapPtr rtvHeap, dsvHeap;
		std::uint32_t count = 0;
		std::array<rhi::DescriptorSlot, Draws::kColorTargets> colours{};
		std::array<rhi::ResourceHandle, Draws::kColorTargets> colourResources{};
		rhi::DescriptorSlot depth{};
		rhi::ResourceHandle depthResource{};  // the image the DSV names, to notice a new image of the same resource
		rhi::DescriptorSlot mask{};
		rhi::ResourceHandle maskResource{};
		rhi::DescriptorSlot refraction{};
		rhi::ResourceHandle refractionResource{};
		// The views made at commit, with their heaps, when a recording rebinds some to ORG's slots (SiteImages).
		std::shared_ptr<const void> keep;

		static std::shared_ptr<TargetViews> RebindOf(const std::shared_ptr<const TargetViews>& a_views)
		{
			auto views = std::make_shared<TargetViews>();
			views->native = a_views->native;
			views->nativeDepth = a_views->nativeDepth;
			views->taaMask = a_views->taaMask;
			views->refractionNormals = a_views->refractionNormals;
			views->count = a_views->count;
			views->colours = a_views->colours;
			views->colourResources = a_views->colourResources;
			views->depth = a_views->depth;
			views->depthResource = a_views->depthResource;
			views->mask = a_views->mask;
			views->maskResource = a_views->maskResource;
			views->refraction = a_views->refraction;
			views->refractionResource = a_views->refractionResource;
			views->keep = a_views;
			return views;
		}
	};

	/** @brief One view of a site in a frame, with its cull inputs and culled batches. */
	struct SiteView
	{
		ViewType type = ViewType::Main;
		CullView view;
		bool depthPass = false;
		// A focus mark view's stencil reference, its target's index + 1. 0 for every other view.
		std::uint32_t focusMark = 0;
		// Main colour takes its object words from the depth site's batches, or culls mainView when that site did not run.
		bool colourWords = false;
		CullView mainView;
		const std::vector<ViewBatch>* list = nullptr;
		CulledQueue* queue = nullptr;
		// First person's site also draws the depth run's hosted view, and the two late recordings can run on different threads. The queue
		// has one consumer, so whoever drains it or reads arrived holds this.
		std::mutex consume;
		std::vector<const CulledBatch*> arrived;  // by batch index
		std::uint32_t received = 0;
		// Null uses the run's bindings.
		const RecordBindings* bindings = nullptr;
		// The forward and refraction views, which the view's last cull sorts on the pool (StageForward). Null for others.
		RecordBindings* stageBindings = nullptr;
		std::atomic<std::uint32_t> cullJobs{ 0 };
		std::atomic<bool> staged{ false };
		std::vector<StagedForwardDraw> stagedDraws;
		// Opens when the view's culls are all in, and a staged view is sorted.
		std::shared_ptr<RecordLatch> drawable = std::make_shared<RecordLatch>();
	};

	struct FrameSlot;

	/** @brief The ID target a draw family's depth draws write. */
	struct FamilyTarget
	{
		rhi::DescriptorSlot view{};
		rhi::ResourceHandle resource{};
	};

	/** @brief One site's frame. */
	struct SiteRun
	{
		Site site = Site::Depth;
		FrameSlot* slot = nullptr;
		rhi::Device device;
		std::shared_ptr<const Draws::PassFrame> shape;
		std::shared_ptr<Draws::Resources> resources;
		std::shared_ptr<const TargetViews> targets;  // null when the site attaches its own
		std::shared_ptr<const CullFrame> cullFrame;  // written only by the dispatch
		RecordBindings bindings, refractionBindings;
		std::array<FamilyTarget, Extensions::kDrawFamilies> familyTargets{};  // the depth site's
		std::vector<SiteView*> views;
		SiteView *main = nullptr, *decal = nullptr, *forward = nullptr, *refractionView = nullptr;
		bool refraction = false;
		SiteView* water = nullptr;  // the water mask's or surface's list
		// False once its epoch was not submitted.
		bool valid = true;
		// Per-file state for this run.
		std::shared_ptr<void> shadowState, viewState, familyState;
		// The CPU-frame timeline value after which its site stats can be read.
		std::uint64_t frameValue = 0;
		// Opens when its late pass would not wait for any view (SitePass::WhenRecordable). Armed by AdoptSiteRun. With marksOnly the run
		// records only its focus marks.
		std::shared_ptr<RecordLatch> recordable = std::make_shared<RecordLatch>();
		bool recordableArmed = false;
		// The late passes (SitePart) that have not taken the run yet.
		std::atomic<std::uint32_t> passesLeft{ 1 };
		bool marksOnly = false;
	};

	/** @brief The run a commit kept for its epoch's late passes. */
	struct AdoptedRun
	{
		SiteRun* run = nullptr;
	};

	/** @brief Everything a CPU frame's sites made, kept until the frame's signal completes. */
	struct FrameSlot
	{
		std::uint64_t signal = 0;  // last frame's CPU-frame timeline value, 0 for none
		bool used = false;
		// False for a GPU-driven frame's forward family. Such a slot has no signal and retires by its point on the retirement clock.
		bool ownsEpochs = true;
		std::uint64_t retirePoint = 0;
		bool retireNoted = false;
		bool closed = false;                               // its GPU work is done: its continuations do nothing
		std::vector<CullArena> arenas;                     // per pool worker
		std::vector<std::unique_ptr<CulledQueue>> queues;  // reused, because an EventQueue's ring is never freed
		std::size_t queuesUsed = 0;
		std::deque<SiteView> views;
		std::deque<SiteRun> runs;
		std::vector<std::shared_ptr<const void>> holds;
		std::shared_ptr<const ViewBatchSet> set;
		std::uint32_t sceneFrame = 0;
		// The pool's first indices after the frame's first drawing commit.
		std::vector<std::uint32_t> poolFirsts;
		bool poolFirstsTaken = false;
		// What poolFirsts was taken from. The same geometry and pool serial give the same firsts, so a steady scene keeps them.
		std::uint64_t poolFirstsGeometry = 0;
		std::uint64_t poolFirstsSerial = 0;
		std::uint32_t poolFirstsStale = 0;
		std::shared_ptr<ForwardRows> forwardRows;
		// The main list's depth batches, for colour's object words, and the gate that dispatches colour culls.
		std::unique_ptr<std::atomic<const CulledBatch*>[]> mainDepth;
		std::size_t mainDepthCount = 0;
		std::atomic<std::uint32_t> mainDepthPending{ 0 };
		std::atomic<int> colourGate{ 0 };
		std::function<void()> colourDispatch;
		bool depthRan = false;
		SiteRun* forwardRun = nullptr;
		// A run of this frame clears and draws the refraction normals, so later ones draw over them.
		bool refractionBegun = false;
		// The water mask's and surface's runs, opened by the colour commit.
		std::array<SiteRun*, 2> waterRuns{};
		std::shared_ptr<void> shadowState, viewState, familyState;
		// Pool work still running for this slot's frame. The slot is released only once none is left, and a continuation that starts after
		// the slot moved on does nothing.
		std::atomic<std::uint32_t> outstanding{ 0 };
		std::atomic<std::uint64_t> generation{ 0 };
		FrameCounters counters;
		std::array<std::uint32_t, kSites> siteRuns{}, siteEmpty{};
		std::uint32_t waits = 0;
		std::uint32_t unsortedForward = 0;  // without sort rows
		// Written by cull jobs and read by the GPU until the frame's signal. A frame that needs more grows it, and its overflow draws directly.
		std::shared_ptr<org::Buffer> drawBuffer;
		IndirectBuffer indirect;
		std::atomic<std::uint32_t> drawCursor{ 0 };
	};

	struct State
	{
		rhi::Device device;
		std::shared_ptr<rhi::TimelinePtr> timeline;  // cs.dclf.cpu-frames, on the host's device
		std::uint64_t signalled = 0;                 // the timeline's last value queued
		std::vector<std::unique_ptr<FrameSlot>> slots;
		// Slots that changed places with one of slots whose pool jobs still ran. Never destroyed, since a continuation may still name one.
		std::vector<std::unique_ptr<FrameSlot>> spareSlots;
		std::vector<std::unique_ptr<FrameSlot>> forwardSlots;
		std::uint64_t frames = 0;
		FrameSlot* current = nullptr;
		FrameSlot* signalQueuedFor = nullptr;
		SiteRun* pending = nullptr;    // the site the running epoch body opened
		SiteRun* handedOff = nullptr;  // a GPU-driven frame's forward run, on its way to its epoch's commit
		// By the epoch's run, since the late pass can record when the render thread has already opened the next site. The last late pass
		// (SiteRun::passesLeft) clears the entry.
		org::RunSlots<AdoptedRun> siteRuns;
		bool wasCpu = false;
		std::shared_ptr<const TargetViews> targets;
		// What targets was last checked for. Images change only at a frame boundary, so later runs reuse them.
		const Draws::Resources* targetsFor = nullptr;
		std::uint64_t targetsFrame = ~0ull;
		WindowCounters window;
		std::array<std::uint32_t, kViewTypes> lastDrawn{};
		rhi::CommandSignaturePtr indirectSignature;  // one indexed draw at a draw record's stride, read past its prefix
		rhi::CommandSignaturePtr rowsSignature;      // with bound rows, a record's rows and its draw
		// D3D12 below Shader Model 6.8 needs one per layout: the instance word, then the indexed draw. Made before the first slot has a draw
		// buffer, and only read after.
		std::array<LayoutSignature, 2> layoutSignatures{};
	};

	State& S();

	/** @brief A run with only the frame's parts. */
	SiteRun& NewBareRun(FrameSlot& a_slot, Site a_site);
	/** @brief A main site's run with the commit's shape, resources, targets and bindings. */
	SiteRun& NewRun(FrameSlot& a_slot, Site a_site, const MainCommitInputs& a_inputs);
	SiteView& NewView(FrameSlot& a_slot, SiteRun& a_run, ViewType a_type, const CullView& a_view, bool a_depthPass);
	/** @brief Render thread. Takes the pool's first indices once a frame, without slots whose geometry is no longer the set's. */
	void TakePoolFirsts(FrameSlot& a_slot, const Draws::IndexPool* a_pool);
	/** @brief Marks the run its epoch body opened. */
	void SetPending(SiteRun& a_run);
	/**
	 * @brief Render thread. Hands a_run to the late pass of a GPU-driven frame's epoch, which waits for the run's culls. Returns false and
	 * draws nothing when no upload job publishes the frame's CullFrame (CullFramePromised): it would wait for a later frame, while frame
	 * start waits on this frame's GPU work.
	 */
	bool HandOffRun(SiteRun& a_run);
	/** @brief Render thread. HandOffRun without its checks. The culls of a_run's views must already be dispatched. */
	void HandOffRunNow(SiteRun& a_run);

	/** @brief Any thread. Dispatches a_view's culls on DCLF's pool, never on the caller. */
	void DispatchCulls(FrameSlot& a_slot, SiteRun& a_run, SiteView& a_view, const std::shared_ptr<const CullFrame>& a_frame);

	/** @brief Any thread. Runs a site's dispatches as one frame-critical pool task, so the caller wakes one worker instead of one per cull job. */
	void DispatchSiteCulls(FrameSlot& a_slot, std::function<void()> a_dispatch);

	/** @brief Runs a_then when the cull frame is published, unless the slot moved to another frame first. */
	template <class Then>
	void OnCullFrame(FrameSlot& a_slot, Then a_then)
	{
		const std::uint64_t generation = a_slot.generation.load(std::memory_order_acquire);
		AfterCullFrame(a_slot.sceneFrame, [slot = &a_slot, generation, then = std::move(a_then)](const std::shared_ptr<const CullFrame>& a_frame) {
			slot->outstanding.fetch_add(1, std::memory_order_seq_cst);
			if (slot->generation.load(std::memory_order_seq_cst) == generation)
				then(a_frame);
			slot->outstanding.fetch_sub(1, std::memory_order_acq_rel);
		});
	}

	inline bool DrawsIndirect(const SiteRun& a_run, const SiteView& a_view)
	{
		if (!a_run.slot->indirect.mapped)
			return false;
		switch (a_view.type) {
		case ViewType::Main:
		case ViewType::Sun:
		case ViewType::Spot:
		case ViewType::Point:
		case ViewType::SkyOccluder:
		case ViewType::PrecipOccluder:
			return true;
		default:
			// Ordered streams, and sets with a depth pass (first person), whose colour draws its depth view's batches with other words.
			return IsViewSetType(a_view.type) && DrawsOwnTarget(a_view.type);
		}
	}

	/** @brief Waits for batch a_index and keeps later ones that arrive. */
	const CulledBatch& Await(SiteRun& a_run, SiteView& a_view, std::size_t a_index);
	std::vector<const CulledBatch*> AwaitAll(SiteRun& a_run, SiteView& a_view);
	bool DrainedAll(SiteView& a_view);
	/** @brief Any thread, after a forward list's culls. Points a_bindings at the slot's sort rows, or none when not filled. */
	void TakeSortRows(FrameSlot& a_slot, RecordBindings& a_bindings);

	/** @brief Records a view's pass, each batch as it arrives. Returns the batches in list order. */
	std::vector<const CulledBatch*> RecordViewPass(rhi::CommandList& a_list, SiteRun& a_run, SiteView& a_view, rhi::PassBeginInfo a_begin, RecordBindings const& a_bindings);

	/**
	 * @brief The images a site pass binds: its declared colours, then its depths, each with the view the recording resolves. A frame still
	 * running older graphs binds older images than the resources' current ones, so the views made at commit may name the wrong ones.
	 */
	struct SiteImages
	{
		struct Image
		{
			rhi::DescriptorSlot view{};
			rhi::ResourceHandle resource{};
		};
		std::vector<Image> colours, depths;  // the depth site's colours are the families' ID targets, in family order
	};

	/** @brief What one pass records of its site's run. First person's epoch has two passes, since the membranes come between them. */
	enum class SitePart : std::uint8_t
	{
		Whole,
		Colour,   // first person's buckets, in a CPU-driven frame
		Forward,  // first person's forward part and its refraction normals
	};

	/**
	 * @brief From a site epoch's late pass: records a_part of the site's draws of epoch run a_run, if any, after a full barrier, because
	 * the CPU pipeline's passes write memory the graph does not track.
	 */
	void RecordExecutingSite(Site a_site, rhi::CommandList& a_list, const org::RunRef& a_run, const SiteImages& a_images, SitePart a_part);

	/** @brief Committing thread, after the commit. Calls a_ready once the site's run waits for no view: at once, or on the worker that finishes the last. */
	void WhenSiteRecordable(Site a_site, const org::RunRef& a_run, std::function<void()> a_ready);

	void RecordShadowSite(rhi::CommandList& a_list, SiteRun& a_run);
	void RecordHostedDepthViews(rhi::CommandList& a_list, SiteRun& a_run);
	/** @brief Begins a rendering of the refraction normals. a_clear, for the frame's first, clears them as the engine's RENDER_NORMAL_CLEAR does. */
	void BeginRefractionNormals(rhi::CommandList& a_list, const SiteImages::Image& a_target, rhi::DescriptorSlot a_depth, std::uint32_t a_width, std::uint32_t a_height,
		float a_minDepth, float a_maxDepth, bool a_clear, const char* a_name);
	/** @brief A part of first person's colour. a_images: the main colours, for the forward part the refraction normals, then the depth target. */
	void RecordFirstPersonSite(rhi::CommandList& a_list, SiteRun& a_run, const SiteImages& a_images, SitePart a_part);
	void PrepareFamilies(FrameSlot& a_slot, SiteRun& a_run, const MainCommitInputs& a_inputs);
	void RecordFamilies(rhi::CommandList& a_list, SiteRun& a_run, bool a_depthPass);
}
