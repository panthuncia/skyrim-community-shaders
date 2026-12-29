#include "Features/Skin.h"
#include "SceneRenderer/Gpu/WriterPublish.h"
#include "Simulation/Publication.h"
#include "Snapshot/Holders.h"

#include "CSEditor/EditorWindow.h"
#include "Globals.h"
#include "Snapshot/Publication.h"
#include "State.h"
#include "Utils/ThreadSide.h"

#include <cmath>
#include <utility>

using namespace SkinMaterials;

void Skin::Invalidate()
{
	auto next = std::make_unique<Inputs>();
	next->settings = postedSettings = settings;
	next->revision = ++revision;
	next->materialFiles = materialFiles;
	next->textureFiles = textureFiles;
	next->editorOpen = editor.open;
	next->draftKey = editor.draftKey;
	next->material = editor.material;
	next->draftTarget = editor.draftTarget.key;
	next->character = editor.character;
	next->previewWetness = editor.previewWetness;
	postedInputs.Post(std::move(next));
}

void Skin::ReloadFiles(bool a_textures)
{
	++materialFiles;
	editorLibrary.Reload();
	if (a_textures) {
		++textureFiles;
		debugTextures.Reload();
	}
	Invalidate();
}

void Skin::TakeInputs()
{
	if (auto next = postedInputs.Take()) {
		if (next->materialFiles != inputs->materialFiles)
			library.Reload();
		if (next->textureFiles != inputs->textureFiles)
			textures.Reload();
		inputs = std::move(next);
	}
	characters = SkinCharacters::Get();
	finishedLoads = SkinFiles::FinishedLoads();
}

D3D11_SAMPLER_DESC Skin::DetailSamplerDesc()
{
	D3D11_SAMPLER_DESC sampler{};
	sampler.Filter = D3D11_FILTER_ANISOTROPIC;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
	sampler.MaxAnisotropy = 16;
	sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
	sampler.MaxLOD = D3D11_FLOAT32_MAX;
	return sampler;
}

void Skin::DataLoaded()
{
	SkinFiles::Post(&SkinCharacters::Reload);
}

void Skin::ReloadResources()
{
	ReloadFiles(true);
	editor.thumbnailKey.clear();
	// Files may have been edited outside the game. Drafts without unsaved changes follow the files.
	if (!editor.draftKey.empty() && editor.draftKey == editor.key && !MaterialDirty())
		LoadMaterialDraft(editor.draftKey, false);
	RunJob([]() -> EditorResult {
		SkinCharacters::Reload();
		return [](Skin& a_skin) {
			auto& editor = a_skin.editor;
			if (!editor.draftTarget || a_skin.CharacterDirty())
				return;
			const auto characters = SkinCharacters::Get();
			const auto* saved = SkinCharacters::Find(*characters, editor.draftTarget.key);
			editor.character = editor.characterBaseline = saved ? saved->customization : SkinCharacters::Customization{};
			for (auto& draft : editor.undo)
				draft.character = editor.character;
			for (auto& draft : editor.redo)
				draft.character = editor.character;
			a_skin.Invalidate();
		};
	});
}

void Skin::GameReset()
{
	// References and their 3D are about to be replaced. Materials, character files and drafts do not depend on the save.
	geometries.clear();
	geometryCount.store(0, std::memory_order_relaxed);
	actorWetnessMap.clear();
	worldsEnded.fetch_add(1, std::memory_order_release);
}

void Skin::PostPostLoad()
{
	Snapshot::RegisterCapture(&Skin::Capture);
}

void Skin::Capture(Snapshot::Builder& a_builder)
{
	auto& skin = globals::features::skin;
	if (!skin.loaded)
		return;
	skin.TakeInputs();
	skin.CaptureWetness(a_builder);
	// The owners are checked and the old entries pruned here, on the game side, once per update: the engine's jobs change the scene
	// graph beside the render.
	skin.RevalidateOwners(&a_builder.Built());
	skin.PruneGeometries();
}

bool Skin::RegisterHolders()
{
	Snapshot::Holders::Register({ .name = "Skin.Geometries", .bound = Snapshot::Holders::Bound::World, .side = Snapshot::Holders::Side::Any, .count = [] {
									 return Snapshot::Holders::Count{ .items = globals::features::skin.geometryCount.load(std::memory_order_relaxed) };
								 },
		.holds = "a skin surface Skin resolved a material for: its geometry and property references",
		.end = &Skin::LeaveWorld,
		.order = Snapshot::Holders::EndOrder::Skin });
	return true;
}

void Skin::LeaveWorld()
{
	auto& skin = globals::features::skin;
	skin.geometries.clear();
	skin.geometryCount.store(0, std::memory_order_relaxed);
}

namespace
{
	[[maybe_unused]] const bool g_skinHolders = Skin::RegisterHolders();
}

void Skin::PruneGeometries()
{
	// Entries hold references on engine geometry, so the last release runs engine destructors: game side.
	ThreadSide::ExpectGame("Advanced Skin's geometry entries release");
	const auto frame = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
	if (frame - lastPrune < 120)
		return;
	lastPrune = frame;
	std::erase_if(geometries, [frame](const auto& item) { return frame - item.second.frame > 600; });
	geometryCount.store(geometries.size(), std::memory_order_relaxed);
	textures.Prune();
}

void Skin::RevalidateOwners(const Snapshot::FrameSnapshot* a_snapshot)
{
	using SceneRenderer::WriterPublish::ActorReader;
	using SceneRenderer::WriterPublish::ReaderCheck;
	// A recorded geometry's owner and compatibility come from its surface record. One without a record is asked itself: its actor hasn't
	// published since the geometry was keyed, or DCLF draws nothing of it.
	const auto* records = a_snapshot ? SceneRenderer::WriterPublish::ReadActors(a_snapshot->sim.get()) : nullptr;
	std::uint64_t fromRecord = 0, noRecord = 0;
	const auto mark = [this](GeometryEntry& a_entry, bool a_stale) { staleRevision += std::exchange(a_entry.stale, a_stale) != a_stale; };
	for (auto& [geometry, entry] : geometries) {
		const auto* published = records ? records->Find(geometry) : nullptr;
		if (const auto* surface = published ? static_cast<const SurfaceInputs*>(published->surface.get()) : nullptr) {
			mark(entry, (entry.actor && surface->owner != entry.actor) || !surface->compatible);
			++fromRecord;
			continue;
		}
		++noRecord;
		mark(entry, IsStale(geometry, entry));
	}
	SceneRenderer::WriterPublish::NoteReader(ActorReader::SkinOwners, ReaderCheck::FromRecord, fromRecord);
	SceneRenderer::WriterPublish::NoteReader(ActorReader::SkinOwners, ReaderCheck::NoRecord, noRecord);
}

bool Skin::IsStale(RE::BSGeometry* a_geometry, const GeometryEntry& a_entry)
{
	// An entry observed from a surface record holds no property: its record's compatibility stands until the next observe.
	const bool compatible = a_entry.property ? SkinMaterials::IsCompatible(a_entry.property.get()) : a_entry.compatible;
	return (a_entry.actor && !SkinSurfaces::Belongs(a_geometry, a_entry.actor.get().get())) || !compatible;
}

bool Skin::SurfaceInputs::SameKeys(const SurfaceInputs& a_other) const
{
	return property == a_other.property && material == a_other.material && textureSet == a_other.textureSet && diffuse == a_other.diffuse &&
	       normal == a_other.normal && parent == a_other.parent && alpha == a_other.alpha && flags == a_other.flags && blending == a_other.blending &&
	       compatible == a_other.compatible && owner == a_other.owner;
}

void Skin::ReadSurfaceKeys(RE::BSGeometry* a_geometry, SurfaceInputs& a_out)
{
	a_out = {};
	if (!a_geometry)
		return;
	const auto& data = a_geometry->GetGeometryRuntimeData();
	auto* property = data.shaderProperty.get();
	a_out.parent = a_geometry->parent;
	a_out.property = property;
	if (const auto* alpha = data.alphaProperty.get()) {
		a_out.alpha = alpha;
		a_out.blending = alpha->GetAlphaBlending();
	}
	if (!property)
		return;
	a_out.flags = property->flags.underlying();
	a_out.material = property->material;
	a_out.compatible = SkinMaterials::IsCompatible(property);
	if (!a_out.compatible)
		return;
	const auto* material = static_cast<const RE::BSLightingShaderMaterialBase*>(property->material);
	a_out.textureSet = material->textureSet.get();
	a_out.diffuse = material->diffuseTexture.get();
	a_out.normal = material->normalTexture.get();
	if (auto* owner = SkinSurfaces::Owner(a_geometry))
		a_out.owner = owner->GetHandle();
}

Skin::SurfaceInputs Skin::ReadSurface(RE::BSGeometry* a_geometry)
{
	SurfaceInputs inputs;
	ReadSurfaceKeys(a_geometry, inputs);
	if (!inputs.compatible)
		return inputs;
	auto* property = a_geometry->GetGeometryRuntimeData().shaderProperty.get();
	inputs.overlay = SkinSurfaces::IsRaceMenuOverlay(a_geometry, property);
	inputs.head = SkinSurfaces::IsHead(a_geometry);
	inputs.thickness = SkinSurfaces::HasThickness(property);
	auto keys = SkinSurfaces::TextureKeys(property);
	inputs.diffuseKey = std::move(keys.diffuse);
	inputs.normalKey = std::move(keys.normal);
	// The owner again, not through its handle: a handle lookup holds a reference, which may not be let go on a job thread.
	if (auto* owner = SkinSurfaces::Owner(a_geometry))
		inputs.target = SkinCharacters::TargetOf(owner).key;
	return inputs;
}

SkinLibrary::Pointer Skin::Materials::Find(const std::string& a_key)
{
	static const auto none = std::make_shared<const SkinLibrary::Entry>();
	if (a_key.empty())
		return none;
	auto entry = files.Find(a_key, waiting);
	return entry ? entry : none;
}

SkinMaterials::Material Skin::Materials::Base(const std::string& a_key)
{
	if (editorOpen && !a_key.empty() && a_key == draftKey)
		return Apply({}, draft);
	const auto entry = Find(a_key);
	return entry->definition.status == Status::Valid ? entry->definition.material : SkinMaterials::Material{};
}

bool Skin::Materials::HasMaterialOverride(const std::string& a_key)
{
	if (a_key.empty())
		return false;
	if (editorOpen && a_key == draftKey)
		return !draft.Empty();
	const auto entry = Find(a_key);
	return entry->definition.status == Status::Valid && !entry->definition.material.Empty();
}

bool Skin::Materials::HasOverride(const std::string& a_key, const SkinCharacters::Customization* a_customization)
{
	if (HasMaterialOverride(a_key))
		return true;
	if (!a_customization || a_key.empty())
		return false;
	const auto found = a_customization->materials.find(a_key);
	return found != a_customization->materials.end() && !found->second.Empty();
}

std::string Skin::Materials::ActiveKey(const std::string& a_diffuseKey, const std::string& a_normalKey, const SkinCharacters::Customization* a_customization)
{
	if (!a_normalKey.empty() && HasOverride(a_normalKey, a_customization))
		return a_normalKey;
	if (!a_diffuseKey.empty() && HasOverride(a_diffuseKey, a_customization))
		return a_diffuseKey;
	return !a_diffuseKey.empty() ? a_diffuseKey : a_normalKey;
}

SkinMaterials::Material Skin::Materials::Compose(const std::string& a_key, const SkinCharacters::Customization* a_customization)
{
	auto material = Base(a_key);
	if (!a_customization)
		return material;
	material = Apply(material, ScalarsOnly(a_customization->all));
	if (const auto found = a_customization->materials.find(a_key); found != a_customization->materials.end())
		material = Apply(material, found->second);
	return material;
}

const SkinCharacters::Customization* Skin::EditorCustomization() const
{
	return editor.draftTarget ? &editor.character : nullptr;
}

Skin::GeometryEntry& Skin::Observe(RE::BSGeometry* a_geometry, const SurfaceInputs& a_inputs)
{
	auto& entry = geometries[a_geometry];
	entry.frame = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
	// The same test as the live Observe, on the record's keys. The record holds no property, so the entry holds none either.
	if (!entry.geometry || entry.propertyKey != a_inputs.property || entry.materialPointer != a_inputs.material || entry.textureSet != a_inputs.textureSet ||
		entry.diffuse != a_inputs.diffuse || entry.normal != a_inputs.normal || entry.actor != a_inputs.owner || entry.parent != a_inputs.parent) {
		entry.geometry = RE::NiPointer(a_geometry);
		entry.property = nullptr;
		entry.propertyKey = a_inputs.property;
		entry.compatible = a_inputs.compatible;
		entry.materialPointer = static_cast<const RE::BSShaderMaterial*>(a_inputs.material);
		entry.textureSet = static_cast<const RE::BSTextureSet*>(a_inputs.textureSet);
		entry.diffuse = static_cast<const RE::NiSourceTexture*>(a_inputs.diffuse);
		entry.normal = static_cast<const RE::NiSourceTexture*>(a_inputs.normal);
		entry.parent = static_cast<RE::NiAVObject*>(const_cast<void*>(a_inputs.parent));
		entry.actor = a_inputs.owner;
		entry.target = a_inputs.target;
		entry.diffuseKey = a_inputs.diffuseKey;
		entry.normalKey = a_inputs.normalKey;
		entry.activeKey.clear();
		entry.head = a_inputs.head;
		entry.thickness = a_inputs.thickness;
		entry.ready = false;
		entry.stale = false;
	}
	return entry;
}

Skin::GeometryEntry& Skin::Observe(RE::BSGeometry* a_geometry, RE::BSShaderProperty* a_property)
{
	auto& entry = geometries[a_geometry];
	entry.frame = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
	auto* material = static_cast<RE::BSLightingShaderMaterialBase*>(a_property->material);
	auto* actor = SkinSurfaces::Owner(a_geometry);
	const auto actorHandle = actor ? actor->GetHandle() : RE::ActorHandle{};
	if (!entry.geometry || entry.propertyKey != a_property || entry.materialPointer != material ||
		entry.textureSet != material->textureSet.get() || entry.diffuse != material->diffuseTexture.get() ||
		entry.normal != material->normalTexture.get() || entry.actor != actorHandle || entry.parent != a_geometry->parent) {
		entry.geometry = RE::NiPointer(a_geometry);
		entry.property = RE::NiPointer(a_property);
		entry.propertyKey = a_property;
		entry.compatible = true;
		entry.materialPointer = material;
		entry.textureSet = material->textureSet.get();
		entry.diffuse = material->diffuseTexture.get();
		entry.normal = material->normalTexture.get();
		entry.parent = a_geometry->parent;
		entry.actor = actorHandle;
		entry.target = SkinCharacters::TargetOf(actor).key;
		const auto keys = SkinSurfaces::TextureKeys(a_property);
		entry.diffuseKey = keys.diffuse;
		entry.normalKey = keys.normal;
		entry.activeKey.clear();
		entry.head = SkinSurfaces::IsHead(a_geometry);
		entry.thickness = SkinSurfaces::HasThickness(a_property);
		entry.ready = false;
		entry.stale = false;
	}
	return entry;
}

void Skin::Prepare(GeometryEntry& a_entry)
{
	a_entry.textures = {};
	a_entry.waiting = false;
	const auto texture = [&](const std::string& a_path) { return a_path.empty() ? TextureCache::Pointer{} : textures.Find(a_path, a_entry.waiting); };
	try {
		Materials materials{ library, inputs->editorOpen, inputs->draftKey, inputs->material };
		const SkinCharacters::Customization* customization = nullptr;
		if (!a_entry.target.empty()) {
			if (inputs->editorOpen && a_entry.target == inputs->draftTarget)
				customization = &inputs->character;
			else if (const auto* character = SkinCharacters::Find(*characters, a_entry.target))
				customization = &character->customization;
		}
		a_entry.activeKey = materials.ActiveKey(a_entry.diffuseKey, a_entry.normalKey, customization);
		a_entry.effective = Resolve(materials.Compose(a_entry.activeKey, customization), inputs->settings.DefaultProfile);
		a_entry.waiting = materials.waiting;
		for (size_t i = 0; i < a_entry.textures.size(); ++i) {
			try {
				a_entry.textures[i] = texture(NormalizeTexturePath(a_entry.effective.textures[i]));
			} catch (const std::exception&) {
				// A path that is no texture path counts as no texture.
			}
		}
		if (a_entry.effective.textures[2].empty())
			a_entry.textures[2] = texture(inputs->settings.DetailTexture);
	} catch (const std::exception&) {
		a_entry.effective = Resolve({}, inputs->settings.DefaultProfile);
	}
	a_entry.revision = inputs->revision;
	a_entry.characterRevision = characters->revision;
	a_entry.finishedLoads = finishedLoads;
	a_entry.ready = true;
}

void Skin::Prepass()
{
	TakeEditorResults();
	const bool open = EditorWindow::GetSingleton()->open;
	if (editor.open != open) {
		// Drafts preview only while the editor is open.
		editor.open = open;
		if (!open)
			editor.previewWetness = -1;
		Invalidate();
	} else if (settings != postedSettings) {
		// Something other than this feature's own page changed them.
		Invalidate();
	}
}

Skin::SkinData Skin::MakeData(const Settings& a_settings, const SkinMaterials::Material& a_material, bool a_head)
{
	auto p = a_material.parameters;
	const auto fields = ParameterTable();
	for (size_t i = 0; i < fields.size(); ++i) {
		const auto& field = fields[i];
		auto& value = p.values[i];
		value = std::isfinite(value) ? std::clamp(value, field.minimum, field.maximum) : field.initial;
	}
	SkinData data{};
	data.skinParams = float4{ p[Parameter::Roughness], p[Parameter::SecondaryRoughness], p[Parameter::SpecularTextureMultiplier], float(a_settings.EnableSkin) };
	data.skinParams2 = float4{ p[Parameter::SecondarySpecularStrength], a_settings.ExtraSkinWetness, p[Parameter::Reflectance], p[Parameter::BaseColorMultiplier] };
	const float bodyTiling = a_head ? 1.0f : p[Parameter::BodyTilingMultiplier];
	data.skinDetailParams = float4{ p[Parameter::DetailTiling] * bodyTiling, bodyTiling, p[Parameter::DetailStrength], float(p[Parameter::DetailEnabled] != 0) };
	data.sssParams = float4{ p[Parameter::Transmission], p[Parameter::TransmissionDepth], p[Parameter::SSSAmount], p[Parameter::TransmissionEnabled] };
	data.fuzzParams = float4{ p[Parameter::Fuzz], p[Parameter::FuzzRoughness], p[Parameter::FuzzF0], p[Parameter::ExtraEdgeRoughness] };
	data.physicalParams = float4{ p[Parameter::PhysicalMainRoughnessMultiplier], p[Parameter::PhysicalSecondRoughnessMultiplier], p[Parameter::PhysicalSpecularStrength], p[Parameter::WetResponse] };
	data.wetParams = a_settings.WetParams;
	return data;
}

Skin::SkinData Skin::GetCommonBufferData()
{
	return MakeData(settings, Resolve({}, settings.DefaultProfile), false);
}

Skin::GeometryMaterial Skin::ResolveGeometryMaterial(RE::BSGeometry* a_geometry, RE::BSShaderProperty* a_property)
{
	GeometryMaterial result;
	result.profile = MakeData(inputs->settings, Resolve({}, inputs->settings.DefaultProfile), false);
	result.profile.skinParams.w = 0;
	if (!a_geometry || SkinSurfaces::IsRaceMenuOverlay(a_geometry, a_property) || !SkinMaterials::IsCompatible(a_property))
		return result;
	return MaterialOf(Observe(a_geometry, a_property), std::move(result));
}

Skin::GeometryMaterial Skin::ResolveGeometryMaterial(RE::BSGeometry* a_geometry, const SurfaceInputs& a_inputs)
{
	GeometryMaterial result;
	result.profile = MakeData(inputs->settings, Resolve({}, inputs->settings.DefaultProfile), false);
	result.profile.skinParams.w = 0;
	if (!a_geometry || a_inputs.overlay || !a_inputs.compatible)
		return result;
	return MaterialOf(Observe(a_geometry, a_inputs), std::move(result));
}

Skin::GeometryMaterial Skin::MaterialOf(GeometryEntry& entry, GeometryMaterial result)
{
	ThreadSide::ExpectGame("Advanced Skin's materials");
	result.profile = MakeData(inputs->settings, Resolve({}, inputs->settings.DefaultProfile), entry.head);
	result.profile.skinDetailParams.w = 0;
	// The capture checked the owners (RevalidateOwners).
	if (entry.stale)
		return result;
	if (!entry.ready || entry.revision != inputs->revision || entry.characterRevision != characters->revision ||
		(entry.waiting && entry.finishedLoads != finishedLoads))
		Prepare(entry);
	result.profile = MakeData(inputs->settings, entry.effective, entry.head);
	for (size_t i = 0; i < result.views.size(); ++i) {
		if (entry.textures[i] && (i == 2 || !entry.textures[i]->reconstructNormal))
			result.views[i] = entry.textures[i]->view;
	}
	result.materialFlags = float4{ float(bool(result.views[0])), float(bool(result.views[1])),
		float(entry.textures[2] && entry.textures[2]->reconstructNormal), float(entry.thickness) };
	if (!result.views[2])
		result.profile.skinDetailParams.w = 0;
	if (inputs->editorOpen && inputs->previewWetness >= 0 &&
		((!inputs->draftKey.empty() && (entry.activeKey == inputs->draftKey || entry.diffuseKey == inputs->draftKey || entry.normalKey == inputs->draftKey)) ||
			(!entry.target.empty() && entry.target == inputs->draftTarget)))
		result.previewWetness = inputs->previewWetness;
	return result;
}

uint64_t Skin::MaterialRevision() const
{
	// Each part only grows, so the sum changes with any of them.
	return inputs->revision + characters->revision + staleRevision + finishedLoads;
}
