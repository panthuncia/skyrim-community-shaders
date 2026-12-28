#pragma once

#include "I18n/I18n.h"
#include "RenderGraph/Async/EventQueue.h"
#include "RenderGraph/Async/LatestSlot.h"
#include "Skin/Editor/Files.h"
#include "Skin/Editor/ResourceBrowser.h"
#include "Skin/Editor/TextureTools.h"
#include "Skin/Material/Library.h"
#include "Skin/Persistence/Characters.h"
#include "Skin/Runtime/FileJobs.h"
#include "Skin/Runtime/Surfaces.h"
#include "Skin/Runtime/Textures.h"
#include "Snapshot/FrameSnapshot.h"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

struct Skin : Feature
{
	static Skin* GetSingleton()
	{
		static Skin singleton;
		return &singleton;
	}
	/** @brief Start-up: Skin's rows in the holder table (Snapshot/Holders.h). */
	static bool RegisterHolders();
	/** @brief Main thread, at the world's end: drops the geometry entries. */
	static void LeaveWorld();
	std::string GetName() override { return "Advanced Skin"; }
	std::string GetDisplayName() override { return T("feature.skin.name", "Advanced Skin"); }
	std::string GetShortName() override { return "Skin"; }
	std::string_view GetShaderDefineName() override { return "CS_SKIN"; }
	std::string_view GetCategory() const override { return FeatureCategories::kCharacters; }
	std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.skin.summary_texture_materials", "Physically based skin whose materials follow the skin texture, with file-based character adjustments shared across saves."),
			{ T("feature.skin.roughness_fuzz_and_reflectance_controls", "Roughness, fuzz and reflectance controls"), T("feature.skin.detail_normals_with_a_main_uv_region_mask", "Detail normals with a main-UV region mask"),
				T("feature.skin.independent_transmission_and_post_process_sss_strength", "Independent transmission and post-process SSS strength"), T("feature.skin.summary_editor", "In-game material editor with live preview") } };
	}
	bool HasShaderDefine(RE::BSShader::Type a_type) override { return a_type == RE::BSShader::Type::Lighting; }
	void RestoreDefaultSettings() override;
	void DrawSettings() override;
	bool HasDebugSection() const override { return true; }
	void DrawDebugSection() override;
	void LoadSettings(json& a_json) override;
	void SaveSettings(json& a_json) override;
	void Prepass() override;
	void PostPostLoad() override;
	void DataLoaded() override;
	void GameReset() override;
	void DrawMaterialEditor();
	/// Page header subtitle and right-aligned page actions, drawn by the CS Editor beside the page title.
	std::string GetEditorSubtitle();
	void DrawEditorPageActions();
	/**
	 * @brief Per-geometry wetness (sweat, water submersion, fade) of the actor that owns a geometry, from the adopted snapshot's
	 * WetnessBlock. Public for Drawcall Limit Fix, whose game half fills the per-geometry value of its draws from the snapshot it builds.
	 * @return (sweat, waterWetness, positionZ, waterDepth); zero when its owner isn't a captured actor. Nothing for a geometry without
	 * an owner, such as one just detached from its actor.
	 */
	std::optional<float4> GetWetness(RE::BSGeometry* a_geometry);

	/** @brief Every loaded actor's wetness for the update, taken on the game side (CaptureWetness). Sorted by actor. */
	struct WetnessBlock
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::SkinWetness;
		struct Entry
		{
			const RE::TESObjectREFR* actor = nullptr;  // identity only: the render side never dereferences it
			float4 wetness{ 0, 0, 0, 0 };
			bool operator==(const Entry&) const = default;
		};
		std::vector<Entry> actors;
		bool operator==(const WetnessBlock&) const = default;
	};

	struct Settings
	{
		bool EnableSkin = true;
		SkinMaterials::Parameters DefaultProfile;
		std::string DetailTexture = "Data/Shaders/Skin/skin_detail_n.dds";
		float ExtraSkinWetness = 0.0f;
		float WetFadeTime = 10.0f;
		float StartSweat = 0.75f;
		float FullSweat = 0.15f;
		float4 WetParams{ 512.0f, 0.7f, 10.0f, 4.0f };
		/// Mod folder that receives material files saved by the editor; empty means the game's Data folder.
		std::string MaterialOutputFolder;
		bool operator==(const Settings&) const = default;
	} settings;  ///< The render side's. The game side reads the copy in its Inputs.

	struct alignas(16) SkinData
	{
		float4 skinParams;
		float4 skinParams2;
		float4 skinDetailParams;
		float4 sssParams;
		float4 fuzzParams;
		float4 physicalParams;
		float4 wetParams;
	};
	static_assert(sizeof(SkinData) == 112);
	SkinData GetCommonBufferData();

	/// A geometry's material, less the wetness.
	struct GeometryMaterial
	{
		float4 materialFlags{ 0, 0, 0, 0 };  ///< t71 bound, t74 bound, t72 is a BC5 normal-only map, thickness.
		SkinData profile{};
		std::array<winrt::com_ptr<ID3D11ShaderResourceView>, SkinMaterials::TextureCount> views;  ///< t71, t74 and t72; null when absent.
		std::optional<float> previewWetness;                                                      ///< The editor's preview sweat, replacing the actor's wetness.
	};
	/**
	 * @brief Resolves a geometry's material for Drawcall Limit Fix's rows, from its live engine state. A material file or texture that is
	 * still being read is left out, and MaterialRevision changes when it is there. Game side.
	 */
	GeometryMaterial ResolveGeometryMaterial(RE::BSGeometry* a_geometry, RE::BSShaderProperty* a_property);

	/**
	* @brief Everything ResolveGeometryMaterial and the owner check read from a geometry's engine state, taken at once: the simulation
	* publication's surface record, made where the actor's record is made. Pointers are keys, never followed.
	*/
	struct SurfaceInputs
	{
		const void* property = nullptr;
		const void* material = nullptr;
		const void* textureSet = nullptr;
		const void* diffuse = nullptr;
		const void* normal = nullptr;
		const void* parent = nullptr;
		const void* alpha = nullptr;
		std::uint64_t flags = 0;  // the property's flags
		bool blending = false;    // the alpha property blends
		bool compatible = false;  // SkinMaterials::IsCompatible
		RE::ActorHandle owner;    // SkinSurfaces::Owner (compatible surfaces only)
		// Compatible surfaces only:
		bool overlay = false;  // SkinSurfaces::IsRaceMenuOverlay
		bool head = false;
		bool thickness = false;
		std::string target;  // SkinCharacters::TargetOf(owner).key
		std::string diffuseKey;
		std::string normalKey;

		/** @brief The pointers, flags and owner: the strings and part flags follow from them. */
		bool SameKeys(const SurfaceInputs& a_other) const;
		bool operator==(const SurfaceInputs&) const = default;
	};
	/** @brief The keys, flags and owner of a_geometry's surface. Any thread that may read the geometry. */
	static void ReadSurfaceKeys(RE::BSGeometry* a_geometry, SurfaceInputs& a_out);
	/** @brief The whole surface: ReadSurfaceKeys, then the texture keys, part flags and target. */
	static SurfaceInputs ReadSurface(RE::BSGeometry* a_geometry);
	/** @brief ResolveGeometryMaterial from a surface record instead of the engine. a_geometry is a key the entry holds. Game side. */
	GeometryMaterial ResolveGeometryMaterial(RE::BSGeometry* a_geometry, const SurfaceInputs& a_inputs);
	/**
	 * @brief Changes whenever ResolveGeometryMaterial could return something else for a geometry whose property, material,
	 * textures and parent are unchanged. Drawcall Limit Fix keeps a geometry's material until it changes. Game side.
	 */
	uint64_t MaterialRevision() const;
	/// The detail normal sampler (s15).
	static D3D11_SAMPLER_DESC DetailSamplerDesc();
	enum class Layer
	{
		Material,          ///< The texture material file shared by everyone showing the texture.
		CharacterAll,      ///< Scalars applied to every skin surface of one character.
		CharacterMaterial  ///< Changes applied to one character while it shows one texture.
	};
	/// Where the value a control shows comes from, relative to the layer being edited.
	struct Provenance
	{
		bool own = false;                    ///< This layer sets it.
		std::optional<Layer> overriddenBy;   ///< A higher layer of the selected character sets it too.
		std::optional<Layer> inheritedFrom;  ///< Lower layer supplying it; empty for the common settings.
	};

private:
	/**
	 * @brief What the game side reads of the settings and the editor: the render side posts a whole new one at every change
	 * (Invalidate), and the capture takes the newest.
	 */
	struct Inputs
	{
		Settings settings;
		uint64_t revision = 0;       ///< Counts the changes.
		uint64_t materialFiles = 0;  ///< Changes when the material files must be read again.
		uint64_t textureFiles = 0;   ///< Changes when the textures must be read again.
		bool editorOpen = false;     ///< The drafts below preview only while the editor is open.
		std::string draftKey;
		SkinMaterials::Changes material;
		std::string draftTarget;
		SkinCharacters::Customization character;
		float previewWetness = -1.0f;
	};
	using MaterialCache = SkinFiles::Cache<SkinLibrary::Entry>;
	using TextureCache = SkinFiles::Cache<SkinTextures::Resource>;
	/** @brief The texture materials as one side sees them: its own cache of the files, under the editor's draft. Made for one call. */
	struct Materials
	{
		MaterialCache& files;
		bool editorOpen;
		const std::string& draftKey;
		const SkinMaterials::Changes& draft;
		bool waiting = false;  ///< A file asked for is still being read; its last content, or none, was used.

		/// Never null: an empty entry while the first read is under way.
		SkinLibrary::Pointer Find(const std::string& a_key);
		SkinMaterials::Material Base(const std::string& a_key);
		bool HasMaterialOverride(const std::string& a_key);
		bool HasOverride(const std::string& a_key, const SkinCharacters::Customization* a_customization);
		std::string ActiveKey(const std::string& a_diffuseKey, const std::string& a_normalKey, const SkinCharacters::Customization* a_customization);
		SkinMaterials::Material Compose(const std::string& a_key, const SkinCharacters::Customization* a_customization);
	};
	struct GeometryEntry
	{
		RE::NiPointer<RE::BSGeometry> geometry;
		RE::NiPointer<RE::BSShaderProperty> property;  ///< Held when observed live; null when observed from a surface record.
		const void* propertyKey = nullptr;
		bool compatible = false;  ///< The surface record's IsCompatible, for an entry observed from it.
		const RE::BSShaderMaterial* materialPointer = nullptr;
		const RE::BSTextureSet* textureSet = nullptr;
		const RE::NiSourceTexture* diffuse = nullptr;
		const RE::NiSourceTexture* normal = nullptr;
		RE::NiAVObject* parent = nullptr;
		RE::ActorHandle actor;
		std::string target;  ///< `SkinCharacters::Target::key` of the owner; empty when it has none.
		std::string diffuseKey;
		std::string normalKey;
		std::string activeKey;
		SkinMaterials::Material effective;
		std::array<TextureCache::Pointer, SkinMaterials::TextureCount> textures;
		uint32_t frame = 0;
		uint64_t revision = 0;
		uint64_t characterRevision = 0;
		uint64_t finishedLoads = 0;
		bool ready = false;
		bool waiting = false;  ///< Prepared without a file or texture that is still being read.
		bool head = false;
		bool thickness = false;
		bool stale = false;  ///< Its actor no longer owns it, or its property is not a skin's (RevalidateOwners).
	};
	/**
	 * @brief Marks the entries whose actor no longer owns the geometry, or whose property is not compatible: walks actors' 3D and
	 * reads properties, so it is game-side work, at the snapshot capture.
	 */
	void RevalidateOwners(const Snapshot::FrameSnapshot* a_snapshot);
	/** @brief Drops the entries no draw observed for 600 render frames, and the textures only they used. Game side, at the capture. */
	void PruneGeometries();
	/** @brief Whether a_entry is stale: its actor no longer owns a_geometry, or its property is not compatible. Game-side reads, no lock. */
	static bool IsStale(RE::BSGeometry* a_geometry, const GeometryEntry& a_entry);
	static void Capture(Snapshot::Builder& a_builder);
	/**
	 * @brief Fills WetnessBlock: reads each loaded actor's stamina, water and position, and steps its fades by the update's game
	 * time. Game side.
	 */
	void CaptureWetness(Snapshot::Builder& a_builder);
	/** @brief An actor's fading wetness. Game side. */
	struct ActorWetnessCacheEntry
	{
		const RE::TESObjectREFR* actor = nullptr;  // identity check only; never dereferenced from the cache
		float4 wetness{ 0, 0, 0, 0 };
		uint32_t capture = 0;  // the wetness capture that last saw the actor
	};
	uint32_t wetnessCaptures = 0;
	// The NPCs' entries, read once a lane step (Simulation::NpcGeneration) and reused until the next; the fade time between.
	Snapshot::LaneStep wetnessNpcGeneration;
	float wetnessNpcFadeSeconds = 0.0f;
	uint32_t wetnessNpcCapture = 0;  // the capture of the last NPC read
	std::vector<WetnessBlock::Entry> wetnessNpcEntries;
	struct Editor
	{
		struct Surface
		{
			std::string diffuseKey;
			std::string normalKey;
			SkinSurfaces::Description description;
		};
		struct Draft
		{
			SkinMaterials::Changes material;
			SkinCharacters::Customization character;
			bool operator==(const Draft&) const = default;
		};
		enum class Source
		{
			None,
			Player,
			Console
		};
		Layer layer = Layer::Material;
		int section = 0;
		Source source = Source::None;
		RE::ActorHandle actor;
		std::string actorName;
		std::vector<Surface> surfaces;
		uint32_t lastRefresh = 0;
		std::string filter;
		std::string key;            ///< Selected skin texture.
		std::string draftKey;       ///< The texture the draft is of. Differs from key while that texture's file is read.
		uint64_t draftRequest = 0;  ///< The newest LoadMaterialDraft. An older one's result is dropped.
		SkinMaterials::Changes material, materialBaseline;
		std::string fingerprintWarning;
		bool recordFingerprint = true;
		SkinCharacters::Target draftTarget;
		SkinCharacters::Customization character, characterBaseline;
		std::vector<Draft> undo, redo;
		SkinEditor::TextureTools tools;
		SkinEditor::ResourceBrowser browser;
		std::string toolsOutput;  ///< Resource path the texture tools write to.
		bool toolsWindow = false;
		SkinTextures::Resource thumbnail;
		std::string thumbnailKey;
		std::string generatedDDS;
		bool building = false;  ///< The texture tools' DDS is being made.
		bool generatedDetail = false;
		bool open = false;
		bool discardConfirmed = false;
		std::function<void()> pendingAction;
		bool clearRequested = false;
		bool showProblems = false;
		bool editGesture = false;
		float previewWetness = -1.0f;
		int channel = 0;
		int texturePreview = 0;
		int textureRoleFilter = 0;
		uint32_t worldsEnded = 0;  ///< The worldsEnded this editor followed.
	};
	/// What a file job hands back to the editor. Runs on the thread that draws the menu.
	using EditorResult = std::function<void(Skin&)>;

	// The game side's: the captures, and the resolves of Drawcall Limit Fix's game half.
	std::unique_ptr<const Inputs> inputs = std::make_unique<Inputs>();
	SkinCharacters::Snapshot characters = std::make_shared<const SkinCharacters::State>();
	std::unordered_map<RE::BSGeometry*, GeometryEntry> geometries;
	MaterialCache library{ &SkinLibrary::Read };
	TextureCache textures{ &SkinTextures::Load };
	std::unordered_map<uint32_t, ActorWetnessCacheEntry> actorWetnessMap;
	uint64_t staleRevision = 0;  ///< Counts the changes of entries' stale flags.
	uint64_t finishedLoads = 0;  ///< SkinFiles::FinishedLoads at the last capture.
	uint32_t lastPrune = 0;      ///< the render frame of the last prune

	// The render side's: the settings, the editor and the menu.
	Editor editor;
	MaterialCache editorLibrary{ &SkinLibrary::Read };
	TextureCache debugTextures{ &SkinTextures::Load };
	Settings postedSettings;  ///< The settings of the last Inputs.
	uint64_t revision = 0, materialFiles = 0, textureFiles = 0;

	// Between them.
	RenderGraph::Frame::LatestSlot<Inputs, RenderGraph::Frame::WholeValue> postedInputs;
	std::atomic<uint32_t> worldsEnded{ 0 };       ///< GameReset counts; the editor lets go of its character.
	std::atomic<std::size_t> geometryCount{ 0 };  ///< For the holder table.

	/** @brief Posts new Inputs. Render side, after every change of the settings or the drafts. */
	void Invalidate();
	/** @brief Invalidate, and the material files are read again; with a_textures also the textures. */
	void ReloadFiles(bool a_textures);
	/** @brief Takes the newest Inputs, character files and finished loads. Game side. */
	void TakeInputs();
	void Prepare(GeometryEntry& a_entry);
	const SkinCharacters::Customization* EditorCustomization() const;
	Materials EditorMaterials() { return { editorLibrary, editor.open, editor.draftKey, editor.material }; }
	static SkinData MakeData(const Settings& a_settings, const SkinMaterials::Material& a_material, bool a_head);
	GeometryEntry& Observe(RE::BSGeometry* a_geometry, RE::BSShaderProperty* a_property);
	GeometryEntry& Observe(RE::BSGeometry* a_geometry, const SurfaceInputs& a_inputs);
	GeometryMaterial MaterialOf(GeometryEntry& a_entry, GeometryMaterial a_result);

	// Editor
	/**
	 * @brief Runs a_work as a file job. What it returns runs on the menu's thread once the job is done (TakeEditorResults); if it throws, the
	 * message is shown and a_failed runs instead. a_save: it writes a player's file, so the game's exit waits for it.
	 */
	void RunJob(std::function<EditorResult()> a_work, bool a_save = false, EditorResult a_failed = {});
	/** @brief Runs the finished jobs' results, and drops the character of a world that ended. */
	void TakeEditorResults();
	static RenderGraph::Frame::EventQueue<EditorResult, 64>& EditorResults();
	bool MaterialDirty() const;
	bool CharacterDirty() const;
	bool LayerDirty(Layer a_layer) const;
	bool LayerAvailable(Layer a_layer) const;
	const char* LayerLabel(Layer a_layer) const;
	void Notify(const std::string& a_message, bool a_error = false) const;
	void ChangeEditor(bool a_discards, std::function<void()> a_action);
	void SelectActor(RE::Actor* a_actor, Editor::Source a_source);
	void RefreshSurfaces();
	void SelectKey(const std::string& a_key);
	void LoadMaterialDraft(const std::string& a_key, bool a_clearHistory = true);
	void SaveMaterial(const std::filesystem::path& a_root);
	std::filesystem::path OutputRoot() const;
	void SaveCharacter();
	void SaveLayer();
	void RevertLayer();
	void ClearLayer();
	void ReloadResources();
	void PushUndo(const Editor::Draft& a_before);
	void Undo();
	void Redo();
	SkinMaterials::Changes* LayerChanges(Layer a_layer, bool a_create = false);
	SkinMaterials::Material InheritedMaterial(Layer a_layer);
	Provenance ParameterProvenance(size_t a_parameter, Layer a_layer) const;
	Provenance TextureProvenance(size_t a_texture, Layer a_layer) const;
	void DrawTargetBar();
	void DrawProblems();
	void DrawTextureList();
	void DrawTexturePanel();
	void DrawTextureHeader();
	void DrawLayerStack();
	void DrawLayerToolbar();
	void DrawLayerNote();
	void DrawMaterialControls();
	void DrawParameters(SkinMaterials::Changes& a_changes, const SkinMaterials::Material& a_inherited);
	void DrawTextureInputs(SkinMaterials::Changes& a_changes, const SkinMaterials::Material& a_inherited);
	void DrawTextureChannels(const SkinMaterials::Material& a_material);
	void DrawTextureTools();
	void DrawEditorDialogs();
	void DrawGlobalSettings();
	float GetWaterHeight(const RE::TESObjectREFR* a_ref, const RE::NiPoint3& a_pos);
	/** @brief GetWaterHeight with the reference's own water height already read (a_own; -NI_INFINITY when it has none). */
	static float WaterHeightAt(float a_own, const RE::NiPoint3& a_pos);
};
