#pragma once

#include "Feature.h"
#include "I18n/I18n.h"
#include "Utils/Setting.h"
#include "Vram/Target.h"

/**
 * @brief Sets the video memory target (Vram/Target.h) and keeps to it by unloading the oldest buffered cells.
 *
 * The engine unloads the cells it buffers only when a buffer overflows, on `pcb`, or when its own heap runs out, never for VRAM. Over the
 * threshold this feature unloads a few at a time, then runs `pcb`'s purge so their models and textures go at once. It runs on the main
 * thread after Main::Update's frame jobs, where nothing else touches the cells.
 */
struct VRAMBudget : Feature
{
	VRAMBudget();

	virtual inline std::string GetName() override { return "VRAM Budget"; }
	virtual std::string GetDisplayName() override { return T("feature.vram_budget.name", "VRAM Budget"); }
	virtual inline std::string GetShortName() override { return "VRAMBudget"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kUtility; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.vram_budget.description", "Keeps VRAM use under a share of the GPU's budget: above it, unloads the oldest cells the game keeps cached, and Texture Streaming gives up detail."),
			{ T("feature.vram_budget.key_feature_1", "Unloads cached cells a few at a time, oldest first, until VRAM use is back under the threshold, waiting longer after each step that frees little"),
				T("feature.vram_budget.key_feature_2", "Never touches the cells around the player, the ones ahead of a moving player, or the current interior"),
				T("feature.vram_budget.key_feature_3", "In interiors, also unloads the invisible distant land once the exterior cells are gone") } };
	}

	virtual bool IsCore() const override { return true; }
	/** @brief On although a pre-release core feature: Texture Streaming and the memory pools keep to the target it sets. */
	virtual bool IsDisabledByDefault() const override { return false; }

	virtual void DrawSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	virtual void PostPostLoad() override;

	/** @brief Main thread, once the frame's jobs are done. Runs Tick four times a second. */
	void OnFrameJobsDone();

	struct Settings
	{
		CS::Setting<float> ThresholdPercent = org::services::memory::BudgetTarget::kDefaultPercent;  // at 100, cells are never unloaded
	};

	Settings settings;

private:
	/** @brief One controller cycle: samples VRAM use and takes the next step if it is over. */
	void Tick();

	/** @brief Unloads up to a_cells cells, or takes the step that has to come first, and returns the cells unloaded. o_what stays empty when
	 * nothing is left. */
	std::uint32_t Unload(RE::TES* a_tes, std::uint32_t a_cells, std::string& o_what);

	/** @brief The cells that are safe to unload now, oldest first. */
	std::vector<RE::TESObjectCELL*> PickVictims(RE::TES* a_tes, size_t a_max) const;

	/** @brief Updates usage and budget; false when the driver gives none. */
	bool Sample();

	/**
	 * @brief Whether the engine unloads the place the player leaves before a load brings in the next one. It does so with
	 * bPreemptivelyUnloadCells on, for interiors with more references than iLargeIntRefCount. Off, both are as the game's files say.
	 */
	void SetUnloadBeforeLoads(bool a_tight);

	/** @brief pcb's purge, with IO paused. */
	void Purge();

	void TrackPlayer(std::int64_t a_now);

	/** @brief Each frame: logs the unloaded exterior cells that are loaded again. */
	void TrackReturns(const RE::TES* a_tes, std::int64_t a_now);

	/** @brief Whether the cell is in the ring around the grid, or ahead along the heading where the grid gets in the next seconds. */
	bool GridNeeds(const RE::TESObjectCELL* a_cell, int a_gridRadius) const;

	/** @brief The cell's place relative to the player, for the log. */
	std::string Where(const RE::TESObjectCELL* a_cell) const;

	float playerX = 0.0f;
	float playerY = 0.0f;
	float velocityX = 0.0f;  // units a second, smoothed over the ticks
	float velocityY = 0.0f;
	std::int64_t playerAt = 0;  // steady_clock ticks, as every time here; 0 before the first sample

	struct Unloaded
	{
		RE::FormID id;
		std::int64_t at;
	};
	std::vector<Unloaded> unloadedCells;
	std::int64_t lastFrame = 0;

	/** @brief As the game's files have them. */
	struct IniLoadSettings
	{
		bool preempt;
		std::int32_t references;
	};
	std::optional<IniLoadSettings> iniLoadSettings;
	bool unloadsBeforeLoads = false;

	std::int64_t nextTick = 0;
	enum class Phase
	{
		kIdle,
		kReleasing,  // a step was taken: waiting for the render graph and the engine to let go, then purging again
		kSettling    // purged: waiting to measure the step's response
	};
	Phase phase = Phase::kIdle;
	std::int64_t phaseEnd = 0;
	double stepUsageMiB = 0.0;
	double stepAimMiB = 0.0;     // what the step was to free: the usage over the target, or its cells' share of it
	RE::FormID stepSpace = 0;    // the interior the step was taken in; 0 outside
	std::int64_t hold = 0;       // the wait after the last step that did not pay; 0 after one that did
	std::int64_t holdUntil = 0;
	std::uint32_t stepCells = 0;
	bool stepLearns = true;                          // false for a step whose drop is not per cell (pcb, the distant land)
	double mibPerCell = 64.0;
	RE::TESObjectCELL* terrainUnloadedIn = nullptr;  // the interior whose stay already unloaded the distant land

	// Read by the menu.
	std::atomic<std::uint64_t> usage = 0;
	std::atomic<std::uint64_t> budget = 0;
	std::atomic<std::uint32_t> cellsUnloaded = 0;
	std::atomic<std::uint32_t> steps = 0;
	std::atomic<std::uint32_t> holds = 0;                // steps that did not pay
	std::atomic<std::uint32_t> cellsReturned = 0;        // unloaded cells loaded again within kWatch
	std::atomic<std::uint32_t> cellsReturnedByGrid = 0;  // of those, the ones first seen already in the grid
	std::atomic<float> lastStepMs = 0.0f;
	std::atomic<float> mibPerCellShown = 64.0f;
	std::atomic<bool> exhausted = false;  // over budget with nothing left to unload
};
