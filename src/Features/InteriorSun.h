#pragma once
#include "InteriorSunWindows.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameSnapshot.h"

struct InteriorSun : Feature
{
public:
	virtual inline std::string GetName() override { return "Interior Sun"; }
	virtual std::string GetDisplayName() override { return T("feature.interior_sun.name", "Interior Sun"); }
	virtual inline std::string GetShortName() override { return "InteriorSun"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.interior_sun.description", "Allows for the sun and moon to cast light and shadows into interior spaces."),
			{ T("feature.interior_sun.key_feature_1", "Functions only for explicitly enabled interiors"),
				T("feature.interior_sun.key_feature_2", "Utilizes existing sun, moon, and weather systems"),
				T("feature.interior_sun.key_feature_3", "Includes an option to force double-sided rendering for unprepared interiors"),
				T("feature.interior_sun.key_feature_4", "Fixes geometry culling issues that cause light leakage") } };
	};

	/** @brief Draws the ImGui settings UI for Interior Sun configuration. */
	virtual void DrawSettings() override;
	bool HasDebugSection() const override { return true; }
	/** Lists the window rules Drawcall Limit Fix applies inexactly. */
	void DrawDebugSection() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;
	/** @brief Installs the hooks and patches that give interiors a sun. */
	virtual void PostPostLoad() override;
	/** @brief Updates the interior sun state based on the current cell during the early prepass. */
	virtual void EarlyPrepass() override;
	/** @brief INTERIOR_SUN_WINDOWS (InteriorSunWindows::Wanted). Utility takes it from the shader cache. */
	std::string_view GetShaderDefineName() override { return InteriorSunWindows::Wanted() ? "INTERIOR_SUN_WINDOWS" : ""; }
	bool HasShaderDefine(RE::BSShader::Type a_type) override
	{
		return InteriorSunWindows::Wanted() && (a_type == RE::BSShader::Type::Lighting || a_type == RE::BSShader::Type::ImageSpace);
	}
	/** @brief Declares Drawcall Limit Fix's window entry maps on the render graph. */
	void SetupResources() override;

	/** @brief Registers the menu open/close event handler and loads the window texture mappings. */
	virtual void DataLoaded() override
	{
		MenuOpenCloseEventHandler::Register();
		LoadWindowTextures();
	}

	struct Settings
	{
		bool ForceDoubleSidedRendering = true;
		float InteriorShadowDistance = 5000;
		float WindowGlowMultiplier = 1.0f;
		// The sun enters a room only by its mapped windows and, with DetectOpenings, by the holes in its shell.
		// With DetectOpenings off, a room without mapped windows keeps its usual sunlight.
		bool WindowShadows = true;
		bool DetectOpenings = false;  // only with WindowShadows
		bool TraceOpeningRims = false;
		bool StabilizeShadows = true;
		float MinimumOpeningWidth = 16.0f;
		float MaximumOpeningWidth = 0.0f;
		float MinimumDepthDrop = 64.0f;
		int MinimumRimCoverage = 60;
		float GlobalDirectionalIntensity = 1.0f;
		float InteriorDirectionalIntensity = 1.0f;
		float GlobalVolumetricIntensity = 1.0f;
		float InteriorVolumetricIntensity = 1.0f;

		/** @brief Directional multiplier for a cell: global times scene-preset intensity when interior sun is active, else 1. */
		float GetDirectionalIntensity(bool active) const { return active ? GlobalDirectionalIntensity * InteriorDirectionalIntensity : 1.0f; }
		/** @brief Volumetric multiplier for a cell: global times scene-preset intensity when interior sun is active, else 1. */
		float GetVolumetricIntensity(bool active) const { return active ? GlobalVolumetricIntensity * InteriorVolumetricIntensity : 1.0f; }
	};

	Settings settings;

	// The render side's: set at EarlyPrepass from the snapshot it draws.
	std::atomic<bool> isInteriorWithSun = false;

	/** @brief Hook that intercepts world space queries to enable/disable interior sun based on cell flags. */
	struct GetWorldSpace
	{
		static RE::TESWorldSpace* thunk(RE::TES* tes);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	/** @brief Event handler that resets interior sun state when the main menu opens. */
	class MenuOpenCloseEventHandler : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		/** @brief Processes menu open/close events to reset interior sun state on main menu. */
		virtual RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*);

		/** @brief Registers the singleton event handler with the UI event source. */
		static bool Register()
		{
			static MenuOpenCloseEventHandler singleton;
			auto ui = CS_ENGINE_READ(UI, Other, globals::game::ui);
			if (!ui) {
				logger::error("UI event source not found");
				return false;
			}
			ui->GetEventSource<RE::MenuOpenCloseEvent>()->AddEventSink(&singleton);

			logger::info("Registered {}", typeid(singleton).name());
			return true;
		}
	};

	/**
	 * @brief Checks whether a cell is an interior with sunlight shadow flags enabled.
	 * @param cell The cell to check.
	 * @return True if the cell is an interior configured for sun and sky lighting with sunlight shadows.
	 */
	static bool IsInteriorWithSun(const RE::TESObjectCELL* cell);
	/** @brief The same test from captured data: a_interior is "the TES has an interior cell", a_cellHasSun is CellHasSun of that cell. */
	static bool IsInteriorWithSun(bool a_interior, bool a_cellHasSun);
	/** @brief Whether a cell carries the interior, sky, sky lighting and sunlight shadow flags. */
	static bool CellHasSun(const RE::TESObjectCELL* cell);

	/** @brief Interior Sun's snapshot block: the TES's interior cell and its flags, captured on the game thread. */
	struct Block
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::InteriorSun;

		bool interior = false;         // the TES has an interior cell
		bool cellHasSun = false;       // CellHasSun of that cell
		bool unculledCasters = false;  // Settings::ForceDoubleSidedRendering
		// The settings of the same names, for the window entry maps.
		bool windows = false;  // Settings::WindowShadows
		bool detectOpenings = false;
		bool traceOpeningRims = false;
		float minimumOpeningWidth = 0.0f;
		float maximumOpeningWidth = 0.0f;
		float minimumDepthDrop = 0.0f;
		std::uint32_t minimumRimCoverage = 0;
		std::uint32_t cell = 0;  // the interior cell's form
		bool operator==(const Block&) const = default;
	};

	/** @brief Fills the block. Registered with Snapshot::RegisterCapture in PostPostLoad. Game thread. */
	static void Capture(Snapshot::Builder& a_builder);
	/** @brief Returns whether this feature is loaded and the current cell has interior sun enabled. */
	bool IsActiveInteriorSun() const { return loaded && isInteriorWithSun.load(); }
	/** @brief Directional-light multiplier for the current cell, folded into Linear Lighting's directional multiplier. */
	float GetDirectionalIntensity() const { return settings.GetDirectionalIntensity(IsActiveInteriorSun()); }
	/** @brief Volumetric multiplier for the current cell, applied to vanilla volumetric lighting and height-fog scattering. */
	float GetVolumetricIntensity() const { return settings.GetVolumetricIntensity(IsActiveInteriorSun()); }
	/** @brief Scales the game's volumetric lighting intensity after Sky::UpdateColors blends it for the frame. */
	void OnSkyUpdateColors();
	virtual bool IsCore() const override { return true; };

private:
	/** @brief Reads Data/SKSE/Plugins/CommunityShaders/InteriorSun/InteriorSunWindows.json. */
	void LoadWindowTextures();
	// Gives the loaded rules their mesh groups and pane textures for Drawcall Limit Fix (InteriorSunWindows.h).
	void IndexWindowRules();

	enum class CellFlagExt : uint16_t
	{
		kSunlightShadows = 1 << 15,
	};

	float* gShadowDistance = nullptr;
	float* gInteriorShadowDistance = nullptr;

	static RE::TESWorldSpace* enableInteriorSun;
	static RE::TESWorldSpace* disableInteriorSun;

	/** @brief Game thread, at each capture: queues a write of the interior shadow distance setting when the engine's values are not it. */
	void UpdateInteriorShadowDistance(bool a_sunlitInterior);
};
