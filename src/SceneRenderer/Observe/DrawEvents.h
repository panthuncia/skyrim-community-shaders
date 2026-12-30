#pragma once

// Each is announced with Diagnostics::Notify on the thread its comment names. An event that hands something back carries a reference the
// main path pre-fills with its own answer.

#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/Resources/IndexRanges.h"
#include "Snapshot/ShadowCameras.h"

namespace DCLF::Diagnostics
{
	// The main epochs, on the render thread.

	/** @brief depth is the frame's Z-prepass payload, for the colour epoch only. */
	struct MainEpochDone
	{
		const std::shared_ptr<Draws::Resources>& resources;
		const Draws::MainPayload& payload;
		const Draws::MainPayload* depth;  // or null
		bool depthOnly;
		IndirectDrawStats& stats;
	};

	/** @brief The colour commit's culling latch. */
	struct CullLatchWritten
	{
		const Draws::BuildDrawsLatch& latch;
		// The count readback's region for this run (kNoRegion for none), and what the region's last run counted, or null.
		std::uint32_t countRegion = org::RunReadback::kNoRegion;
		const std::array<std::uint32_t, Draws::kCountWords>* lastCounts = nullptr;
	};

	/** @brief Render thread. */
	struct IndexPoolUpdated
	{
		const Draws::IndexRanges::Update& update;
		const Draws::IndexRanges& pool;
	};

	/** @brief The colour epoch's graph passes are being listed, after the colour draws. An observer may append its own. */
	struct MainGraphPasses
	{
		const std::shared_ptr<Draws::Resources>& resources;
		std::uint32_t epoch;  // RenderGraphRuntime::EpochOf
		std::vector<org::ExternalPassDesc>& out;
	};

	/** @brief The buffer versions the next revision names for the main resources. Snapshot builder, before that revision is recorded. */
	struct MainVersionsSealed
	{
		const Draws::Resources& resources;
		const Draws::NamedVersions& sealed;
	};

	// Stores the builds keep, on the builder's thread or the render thread while the builder is idle.

	/** @brief About to be built from `previous`, or written whole when that is 0. An observer may supply the mirror the delta is copied into. */
	struct ExtrasSending
	{
		std::uint64_t version, previous;
		std::vector<float>*& mirror;
	};

	/** @brief Rows in blocks no live object owns in `tables` are never read. */
	struct ExtrasSent
	{
		std::uint64_t version;
		const Draws::ExtrasOut& rows;
		const SceneTables* tables = nullptr;
	};

	/** @brief A kept store was brought up to `tables`, before its view is taken. */
	template <class Store>
	struct StoreUpdated
	{
		const Store& store;
		const SceneTables& tables;
		std::uint32_t frame;
	};

	struct ShadowBuilt
	{
		const Draws::ShadowInputs& in;
		const SceneTables& tables;
		const Lookups& lookups;
		const Draws::ShadowPayload& payload;
		const Draws::ShadowKept& kept;
	};
}
