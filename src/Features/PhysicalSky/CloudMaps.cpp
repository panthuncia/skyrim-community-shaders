
#include "Features/PhysicalSky/CloudMaps.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Native/Native.h"

#include "EnginePorts/Textures/GpuTextures.h"
#include "Features/PhysicalSky.h"
#include "Features/PhysicalSky/CloudInputs.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "State.h"
#include "Utils/Logging.h"

#include <ORGModuleServices/Passes/GenerateMipsPass.h>
#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/LatchBlock.h>
#include <Resources/ExternalTextureResource.h>

#include <algorithm>
#include <deque>
#include <map>
#include <unordered_map>
#include <unordered_set>

CloudMaps::CloudMaps() = default;
CloudMaps::~CloudMaps() = default;

namespace
{
	using Bind = RenderGraph::AnchorPasses::Bind;
	using Program = CloudMaps::Program;

	constexpr const char* kClientId = "cs.physical-sky.cloud-maps";
	// Below the cloud renderer's 160.
	constexpr std::int32_t kClientOrder = 150;
	constexpr std::int32_t kRendererOrder = 160;

	struct ProgramDesc
	{
		const char* source;
		const wchar_t* entry;
		std::uint32_t words;  // of the push block
	};

	// In Program order (validate-shaders.py reports the push blocks' words).
	constexpr std::array<ProgramDesc, static_cast<std::size_t>(Program::Count)> kPrograms{ {
		{ "PhysicalSky/NdfNoise.cs.hlsl", L"main", 3 },
		{ "PhysicalSky/NdfGenerate.cs.hlsl", L"main", 13 },
		{ "PhysicalSky/MidCloudGenerate.cs.hlsl", L"main", 10 },
		{ "PhysicalSky/CirrusGenerate.cs.hlsl", L"generateWeather", 10 },
		{ "PhysicalSky/LocalNdf.cs.hlsl", L"main", 10 },
		{ "PhysicalSky/StormNdf.cs.hlsl", L"main", 11 },
		{ "PhysicalSky/CloudNoiseGenerate.cs.hlsl", L"generateShape", 7 },
		{ "PhysicalSky/CloudNoiseGenerate.cs.hlsl", L"generateShapeMip", 7 },
		{ "PhysicalSky/CloudNoiseGenerate.cs.hlsl", L"generateAdjustment", 7 },
		{ "PhysicalSky/CloudNoiseGenerate.cs.hlsl", L"generateAdjustmentMip", 7 },
		{ "PhysicalSky/CloudCrossSection.cs.hlsl", L"main", 9 },
	} };

	struct Twin
	{
		std::shared_ptr<GraphResources::Resource> resource;
		std::weak_ptr<const void> held;  // expired when no manager holds the map
		std::uint32_t width = 0, height = 0, mips = 1;
	};

	struct Import
	{
		winrt::com_ptr<ID3D11ShaderResourceView> srv;  // kept, so its address is never reused while cached
		FrameAnchors::Texture texture;
		bool array = false;
	};

	/** @brief One registered step. Two equal descs are the same pass. */
	struct StepDesc
	{
		std::string name;
		std::int32_t order = 0;
		bool mips = false;
		Program program = Program::Count;
		std::vector<Bind> bindings;  // the latch's offset is 0 until the registration places it
		std::uint32_t latchBytes = 0;
		std::shared_ptr<Twin> mipsTexture;
		std::vector<std::shared_ptr<Twin>> twins;
		std::vector<std::shared_ptr<Import>> imports;
		std::uint64_t serial = 0;  // grows with each change of a step
	};
	using StepPtr = std::shared_ptr<const StepDesc>;

	bool SameStep(const StepDesc& a_left, const StepDesc& a_right)
	{
		return a_left.name == a_right.name && a_left.order == a_right.order && a_left.mips == a_right.mips && a_left.program == a_right.program &&
		       a_left.latchBytes == a_right.latchBytes && a_left.mipsTexture == a_right.mipsTexture && a_left.bindings == a_right.bindings;
	}

	struct Registration
	{
		struct Placed
		{
			StepPtr desc;
			std::uint32_t entry = 0;  // dispatches only
			std::uint32_t offset = 0;
			std::uint32_t bytes = 0;
			std::uint32_t width = 0, height = 0, mips = 0;  // mips only
		};
		std::unordered_map<std::string, Placed> steps;
		std::shared_ptr<RenderGraph::RunGate> gate;
		std::shared_ptr<org::LatchBlock> latch;
	};

	/** @brief The client's key: every step the generators hold, and the maps the client registers. */
	struct StepSet
	{
		std::vector<StepPtr> steps;  // in their order inside the client
		std::vector<std::shared_ptr<Twin>> twins;
		std::unordered_set<const Twin*> twinSet;
	};
	using StepSetKey = std::shared_ptr<const StepSet>;

	struct PendingStep
	{
		StepPtr step;
		std::vector<std::byte> constants;
		std::array<std::uint32_t, 3> groups{ 1, 1, 1 };
	};
}

struct CloudMaps::Impl
{
	std::array<RenderGraph::Programs::Fixed<ComputeProgram>, static_cast<std::size_t>(Program::Count)> programs;
	RenderGraph::Programs::Fixed<ComputeProgram> mips;
	std::array<org::OwnedDescriptorBinding, static_cast<std::size_t>(Sampler::Count)> samplers;

	// The next step set, by name.
	std::map<std::string, StepPtr> steps;
	std::uint64_t stepSerial = 0;
	bool dirty = false;

	RenderGraph::Frame::Observed<StepSetKey> stepSet{ "PhysicalSky.CloudMaps.Steps" };
	StepSetKey observedSet;
	RenderGraph::Frame::DeclaredClient client;

	struct Queued
	{
		std::vector<PendingStep> steps;
		bool sequential = false;
	};
	// By manager, oldest first. A commit runs at most one update per manager, so the steps of two updates never mix in a run.
	std::map<std::string, std::deque<Queued>, std::less<>> queues;
	// By manager.
	std::map<std::string, std::uint64_t, std::less<>> committed;

	// Whether the frame's description has the client on.
	bool declared = false;

	bool Pending() const
	{
		return std::ranges::any_of(queues, [](const auto& a_entry) { return !a_entry.second.empty(); });
	}

	/** @brief Queues an update. It replaces the one queued last if neither is sequential and it has every step of that one. */
	void Push(const std::string& a_owner, Queued a_work)
	{
		auto& queue = queues[a_owner];
		const auto covers = [&](const Queued& a_older) {
			return std::ranges::all_of(a_older.steps, [&](const PendingStep& a_old) {
				return std::ranges::any_of(a_work.steps, [&](const PendingStep& a_new) { return a_new.step->name == a_old.step->name; });
			});
		};
		while (!a_work.sequential && !queue.empty() && !queue.back().sequential && covers(queue.back()))
			queue.pop_back();
		queue.push_back(std::move(a_work));
	}

	template <class RunRef>
	static void Run(const Registration& a_registration, const PendingStep& a_pending, const RunRef& a_run)
	{
		const auto& placed = a_registration.steps.at(a_pending.step->name);
		if (a_pending.step->mips) {
			const auto groups = org::services::PlanGenerateMipsGroups(placed.width, placed.height, placed.mips, 1);
			a_registration.latch->Write(a_run, placed.offset, std::as_bytes(std::span(groups)).first((std::min)(groups.size() * sizeof(org::services::GenerateMipsGroups), std::size_t(placed.bytes))));
			return;
		}
		// A newer desc may bind other textures, which these groups and constants don't fit. Its own work is queued behind this one.
		if (placed.desc->serial != a_pending.step->serial)
			return;
		if (!a_pending.constants.empty())
			a_registration.latch->Write(a_run, placed.offset, std::span(a_pending.constants).first((std::min)(a_pending.constants.size(), std::size_t(placed.bytes))));
		a_registration.gate->OpenDispatch(placed.entry, a_pending.groups[0], a_pending.groups[1], a_pending.groups[2]);
	}

	/** @brief Runs each manager's oldest update whose steps the registration holds. */
	void Commit(const Registration& a_registration)
	{
		auto* host = RenderGraphRuntime::Get().Host();
		if (!host)
			return;
		const auto run = org::host::CurrentRun(*host);
		const auto holds = [&](const PendingStep& a_pending) {
			const auto found = a_registration.steps.find(a_pending.step->name);
			// A newer desc serves too: Run leaves this work's dispatch out, and the newer work follows.
			return found != a_registration.steps.end() && found->second.desc->serial >= a_pending.step->serial;
		};
		for (auto& [owner, queue] : queues) {
			if (queue.empty() || !std::ranges::all_of(queue.front().steps, holds))
				continue;
			for (const auto& pending : queue.front().steps)
				Run(a_registration, pending, run);
			queue.pop_front();
			++committed[owner];
		}
	}
};

namespace
{
	std::unordered_map<const GraphResources::Resource*, std::shared_ptr<Twin>>& Twins()
	{
		static std::unordered_map<const GraphResources::Resource*, std::shared_ptr<Twin>> s_twins;
		return s_twins;
	}

	bool s_twinsChanged = false;
	// Registered by the latest registration.
	std::unordered_set<const Twin*> s_registeredTwins;
	// What Gather read last stays registered, though no step uses it.
	std::unordered_map<const Twin*, std::shared_ptr<Twin>> s_inputTwins;
	std::unordered_set<const Import*> s_inputImports;

	std::unordered_map<const ID3D11ShaderResourceView*, std::shared_ptr<Import>>& Imports()
	{
		static std::unordered_map<const ID3D11ShaderResourceView*, std::shared_ptr<Import>> s_imports;
		return s_imports;
	}

	std::shared_ptr<Twin> TwinOf(const CloudTexture& a_texture)
	{
		const auto found = Twins().find(a_texture.map.get());
		return found != Twins().end() ? found->second : nullptr;
	}

	/** @brief A name no live twin has, as the graph registers resources by name. */
	std::string UniqueName(const char* a_name)
	{
		std::string base = a_name ? a_name : "PhysicalSky::CloudMap";
		std::string name = base;
		for (std::uint32_t i = 1; std::ranges::any_of(Twins(), [&](const auto& a_entry) { return a_entry.second->resource->Name() == name; }); ++i)
			name = std::format("{}#{}", base, i);
		return name;
	}

	void PruneTwins()
	{
		std::erase_if(Twins(), [](const auto& a_entry) {
			return a_entry.second->held.expired();
		});
	}

	template <class T>
	std::shared_ptr<const T> Remember(std::shared_ptr<T> a_map)
	{
		// A count of its own, so the graph's references are not counted as a manager's.
		std::shared_ptr<const T> held(a_map.get(), [a_map](const T*) {});
		auto twin = std::make_shared<Twin>();
		twin->held = held;
		twin->width = a_map->Desc().Width;
		twin->height = a_map->Desc().Height;
		twin->mips = a_map->Desc().MipLevels;
		twin->resource = std::move(a_map);
		Twins()[twin->resource.get()] = twin;
		s_twinsChanged = true;
		return held;
	}

	/** @brief A file texture's import. Empty, logged, when the graph can't take it: a preset can name any file. */
	std::shared_ptr<Import> ImportOf(ID3D11ShaderResourceView* a_srv)
	{
		auto& imports = Imports();
		if (const auto found = imports.find(a_srv); found != imports.end())
			return found->second;
		winrt::com_ptr<ID3D11Resource> resource;
		a_srv->GetResource(resource.put());
		D3D11_SHADER_RESOURCE_VIEW_DESC view{};
		a_srv->GetDesc(&view);
		auto entry = std::make_shared<Import>();
		entry->srv.copy_from(a_srv);
		const auto name = std::format("PhysicalSky::CloudFile{}", imports.size());
		if (view.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
			auto texture = resource.try_as<ID3D11Texture2D>();
			entry->texture = texture ? FrameAnchors::ImportTexture("cs.d3d11." + name, { .texture = texture.get(), .srv = a_srv, .immutable = true }) : FrameAnchors::Texture{};
		} else {
			// ImportTexture takes 2D textures only. An array or a volume from a file is immutable, so the graph reads it as it is.
			entry->array = view.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
			if (auto exempt = RenderGraph::Engine::Native::ImmutableTextureOf(resource.get(), view.Format))
				entry->texture = FrameAnchors::Texture(std::move(exempt));
		}
		if (!entry->texture) {
			logger::error("[ORG] Physical Sky cloud maps: the file texture {} could not be put on the render graph", name);
			return nullptr;
		}
		imports[a_srv] = entry;
		return entry;
	}

	void PruneImports(const std::map<std::string, StepPtr>& a_steps)
	{
		std::unordered_set<const Import*> held = s_inputImports;
		for (const auto& [name, step] : a_steps)
			for (const auto& import : step->imports)
				held.insert(import.get());
		std::erase_if(Imports(), [&](const auto& a_entry) {
			return !held.contains(a_entry.second.get());
		});
	}

	/** @brief A texture's graph handle, null for an empty one. Clears a_ok when it can't have one. */
	FrameAnchors::Texture HandleOf(const CloudTexture& a_texture, bool& a_ok)
	{
		if (!a_texture)
			return {};
		if (const auto twin = TwinOf(a_texture)) {
			// The next registration adds a twin that the latest one lacks.
			s_inputTwins.emplace(twin.get(), twin);
			if (!s_registeredTwins.contains(twin.get())) {
				a_ok = false;
				s_twinsChanged = true;
			}
			return RenderGraph::AnchorPasses::TextureOf(*twin->resource);
		}
		if (const auto import = a_texture.file ? ImportOf(a_texture.file.get()) : nullptr) {
			s_inputImports.insert(import.get());
			return import->texture;
		}
		a_ok = false;
		return {};
	}
}

namespace
{
	template <class Texture, class Desc>
	std::shared_ptr<const Texture> MakeMap(Desc a_desc, UINT a_depth, const char* a_name, bool a_array = false,
		GraphResources::Export a_d3d11 = GraphResources::Export::None)
	{
		a_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		a_desc.MiscFlags = a_desc.CPUAccessFlags = 0;
		a_desc.Usage = D3D11_USAGE_DEFAULT;
		if (!a_desc.MipLevels)
			a_desc.MipLevels = static_cast<UINT>(std::bit_width((std::max)({ a_desc.Width, a_desc.Height, a_depth, 1u })));
		const auto name = UniqueName(a_name);
		auto twin = std::make_shared<Texture>(a_desc, name,
			GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent, .d3d11 = a_d3d11, .array = a_array });
		if (!twin->Graph())
			RenderGraph::Fatal(CloudMaps::kName, fmt::format("{} could not be made on the render graph", name));
		return Remember(std::move(twin));
	}
}

CloudMap2D CloudMaps::MakeTexture2D(const D3D11_TEXTURE2D_DESC& a_desc, const char* a_name, bool a_array, GraphResources::Export a_d3d11)
{
	return MakeMap<GraphResources::Texture2D>(a_desc, 1, a_name, a_array, a_d3d11);
}

CloudMap3D CloudMaps::MakeTexture3D(const D3D11_TEXTURE3D_DESC& a_desc, const char* a_name)
{
	return MakeMap<GraphResources::Texture3D>(a_desc, a_desc.Depth, a_name);
}

FrameAnchors::Texture CloudMaps::Registered(const CloudTexture& a_map)
{
	const auto twin = TwinOf(a_map);
	return twin && s_registeredTwins.contains(twin.get()) ? RenderGraph::AnchorPasses::TextureOf(*twin->resource) : FrameAnchors::Texture{};
}

void CloudMaps::Setup(const PhysicalSky& a_feature)
{
	if (!BeginSetup())
		return;
	auto next = std::make_shared<Impl>();
	for (std::size_t i = 0; i < kPrograms.size(); ++i) {
		const auto& program = kPrograms[i];
		next->programs[i] = RenderGraph::Programs::Queue("CloudMaps", ComputeProgram::Desc{ .source = program.source, .entry = program.entry, .constantWords = program.words });
	}
	next->mips = RenderGraph::Programs::Queue("CloudMaps", ComputeProgram::GenerateMips(false));
	next->samplers = { ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearWrap), ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearClamp) };
	if (!std::ranges::all_of(next->samplers, [](const auto& a_sampler) { return static_cast<bool>(a_sampler); }))
		Fatal("the samplers could not be made");
	using namespace RenderGraph::Frame;
	const auto makeClient = [](const std::shared_ptr<Impl>& a_state, const StepSet& a_set, FrameAnchors::ClientDesc& a_client) {
		auto registration = std::make_shared<Registration>();
		std::uint32_t entries = 0, bytes = 0;
		for (const auto& step : a_set.steps) {
			Registration::Placed placed{ .desc = step, .offset = bytes, .bytes = step->latchBytes };
			if (step->mips) {
				placed.width = step->mipsTexture->width;
				placed.height = step->mipsTexture->height;
				placed.mips = step->mipsTexture->mips;
			} else
				placed.entry = entries++;
			bytes += (step->latchBytes + 15u) & ~15u;
			registration->steps[step->name] = placed;
		}
		registration->gate = RenderGraph::RunGate::Create(std::format("{}.gate", kClientId), (std::max)(entries, 1u));
		registration->latch = RenderGraph::MakeLatch(std::format("{}.latch", kClientId), (std::max)(bytes, 16u));

		namespace AnchorPasses = RenderGraph::AnchorPasses;
		const auto base = (std::min)(kClientOrder, kRendererOrder - 1 - static_cast<std::int32_t>(a_set.steps.size()));
		AnchorPasses::Builder builder(FrameAnchors::Anchor::Prepass, kClientId, base, registration->latch, registration->gate);
		for (const auto& step : a_set.steps) {
			const auto& placed = registration->steps[step->name];
			if (step->mips) {
				builder.Add(step->name, FrameAnchors::PassKind::Compute,
					[program = org::services::GenerateMipsProgram{ a_state->mips.Get(), false }, texture = step->mipsTexture->resource->Graph(), latch = registration->latch, offset = placed.offset]() {
						return org::services::MakeGenerateMipsPass(program, texture, { latch, offset });
					});
			} else {
				auto bindings = step->bindings;
				for (auto& bind : bindings)
					if (bind.kind == Bind::Kind::Latch)
						bind.value = placed.offset;
				builder.Add(AnchorPasses::Dispatch{ .name = step->name,
					.program = a_state->programs[static_cast<std::size_t>(step->program)].Get(),
					.bindings = std::move(bindings),
					.gate = placed.entry });
			}
		}
		std::vector<std::shared_ptr<GraphResources::Resource>> resources;
		for (const auto& twin : a_set.twins)
			resources.push_back(twin->resource);

		a_client.id = kClientId;
		a_client.passes = builder.TakeOrFatal(kName);
		a_client.registerResources = [resources = std::move(resources)](org::RenderGraph& a_graph) {
			for (const auto& resource : resources)
				resource->Register(a_graph);
		};
		const std::weak_ptr<Impl> weak = a_state;
		// The maps rarely change. In the other frames the passes record only their barriers. Work submitted after a frame started waits.
		a_client.declared = [weak] {
			const auto state = weak.lock();
			return state && (state->declared = state->Pending());
		};
		a_client.active = [weak] {
			const auto state = weak.lock();
			return state && state->declared && state->Pending();
		};
		a_client.commit = [weak, registration](const FrameAnchors::Point&) {
			if (const auto state = weak.lock())
				state->Commit(*registration);
		};
		logger::info("[ORG] Physical Sky cloud maps: {} registered with {} steps ({} gated dispatches, {} latch bytes)", kClientId, a_set.steps.size(), entries,
			bytes);
	};
	const auto& settings = a_feature.settings;
	const std::weak_ptr<Impl> weak = next;
	next->client = DeclareClient<StepSetKey>(
		kClientId, DependsOn(settings.enabled, settings.enableVolumetricClouds, next->stepSet.Var()),
		[weak](const Inputs& a_in) -> std::optional<StepSetKey> {
			const auto state = weak.lock();
			const auto& sky = globals::features::physicalSky.settings;
			if (!state || !a_in.Get(sky.enabled) || !a_in.Get(sky.enableVolumetricClouds))
				return std::nullopt;
			const auto* set = state->stepSet.Get(a_in);
			if (!set || !*set || (*set)->steps.empty())
				return std::nullopt;
			return *set;
		},
		[weak, makeClient](const StepSetKey& a_set, FrameAnchors::ClientDesc& a_client) {
			const auto state = weak.lock();
			if (!state)
				return false;
			makeClient(state, *a_set, a_client);
			s_registeredTwins = a_set->twinSet;
			return true;
		});
	impl = std::move(next);
	logger::info("[ORG] Physical Sky cloud maps: the generators run on the render graph ({}, Prepass)", kClientId);
}

void CloudMaps::Submit(Work a_work)
{
	if (!IsActive())
		return;
	auto& state = *impl;
	std::vector<StepDesc> needed;
	std::vector<PendingStep> work;
	std::string missing;
	const auto twinBind = [&](const CloudTexture& a_map, StepDesc& a_step, auto&& a_make) {
		const auto twin = TwinOf(a_map);
		if (!twin) {
			missing = std::format("step {} uses a texture that is not a cloud map as one", a_step.name);
			return Bind::Handle(DCLF::GpuTextures::Get().NullIndex());
		}
		a_step.twins.push_back(twin);
		return a_make(*twin->resource);
	};
	const auto srvBind = [&](const Input& a_input, StepDesc& a_step) {
		if (!a_input.texture)
			return Bind::Handle(DCLF::GpuTextures::Get().NullIndex());
		if (!a_input.texture.file)
			return twinBind(a_input.texture, a_step, [&](const GraphResources::Resource& a_twin) { return Bind::Srv(a_twin, a_input.mip); });
		if (const auto import = ImportOf(a_input.texture.file.get())) {
			a_step.imports.push_back(import);
			return import->array ? Bind::SrvArray(import->texture) : Bind::Srv(import->texture);
		}
		missing = std::format("step {} reads a file texture that is not on the render graph", a_step.name);
		return Bind::Handle(DCLF::GpuTextures::Get().NullIndex());
	};
	for (auto& dispatch : a_work.dispatches) {
		StepDesc step{ .name = dispatch.step, .order = dispatch.order, .program = dispatch.program, .latchBytes = static_cast<std::uint32_t>(dispatch.constants.size()) };
		for (const auto& input : dispatch.inputs) {
			switch (input.kind) {
			case Input::Kind::Srv:
				step.bindings.push_back(srvBind(input, step));
				break;
			case Input::Kind::Uav:
				step.bindings.push_back(twinBind(input.texture, step, [&](const GraphResources::Resource& a_twin) { return Bind::Uav(a_twin, input.mip); }));
				break;
			case Input::Kind::UavArray:
				step.bindings.push_back(twinBind(input.texture, step,
					[&](const GraphResources::Resource& a_twin) { return Bind::UavArray(RenderGraph::AnchorPasses::TextureOf(a_twin)); }));
				break;
			case Input::Kind::Sampler:
				step.bindings.push_back(Bind::Handle(state.samplers[input.value].Index()));
				break;
			case Input::Kind::Latch:
				step.bindings.push_back(Bind::Latch(0));
				break;
			case Input::Kind::Word:
				step.bindings.push_back(Bind::Handle(input.value));
				break;
			}
		}
		needed.push_back(std::move(step));
		work.push_back({ {}, std::move(dispatch.constants), dispatch.groups });
	}
	for (const auto& mips : a_work.mips) {
		StepDesc step{ .name = mips.step, .order = mips.order, .mips = true };
		step.mipsTexture = TwinOf(mips.map);
		if (!step.mipsTexture) {
			missing = std::format("step {} makes the mips of no cloud map", mips.step);
			break;
		}
		step.twins.push_back(step.mipsTexture);
		step.latchBytes = (std::max)(step.mipsTexture->mips, 2u) * static_cast<std::uint32_t>(sizeof(org::services::GenerateMipsGroups));
		needed.push_back(std::move(step));
		work.push_back({});
	}
	if (!missing.empty())
		Fatal(missing);
	// EndFrame makes a new step set of new or changed steps. Their work waits for its registration.
	for (std::size_t i = 0; i < needed.size(); ++i) {
		auto& step = needed[i];
		auto found = state.steps.find(step.name);
		if (found == state.steps.end() || !SameStep(*found->second, step)) {
			step.serial = ++state.stepSerial;
			std::string name = step.name;
			found = state.steps.insert_or_assign(std::move(name), std::make_shared<const StepDesc>(std::move(step))).first;
			state.dirty = true;
		}
		work[i].step = found->second;
	}
	if (a_work.owner.empty())
		Fatal("a manager's work names no owner");
	state.Push(a_work.owner, Impl::Queued{ .steps = std::move(work), .sequential = a_work.sequential });
}

std::uint64_t CloudMaps::Committed(std::string_view a_owner) const
{
	if (!impl)
		return 0;
	const auto found = impl->committed.find(a_owner);
	return found == impl->committed.end() ? 0 : found->second;
}

bool CloudMaps::Idle(std::string_view a_owner) const
{
	if (!impl)
		return true;
	const auto found = impl->queues.find(a_owner);
	return found == impl->queues.end() || found->second.empty();
}

void CloudMaps::EndFrame()
{
	if (!IsActive() || (!impl->dirty && !s_twinsChanged))
		return;
	auto& state = *impl;
	state.dirty = false;
	s_twinsChanged = false;
	PruneTwins();
	std::erase_if(state.steps, [](const auto& a_entry) {
		return std::ranges::any_of(a_entry.second->twins, [](const auto& a_twin) { return !Twins().contains(a_twin->resource.get()); });
	});
	PruneImports(state.steps);
	// No registration would hold a dropped step's work.
	for (auto& [owner, queue] : state.queues)
		std::erase_if(queue, [&](const Impl::Queued& a_queued) {
			return std::ranges::any_of(a_queued.steps, [&](const PendingStep& a_pending) { return !state.steps.contains(a_pending.step->name); });
		});

	auto next = std::make_shared<StepSet>();
	for (const auto& [name, step] : state.steps)
		next->steps.push_back(step);
	std::ranges::stable_sort(next->steps, [](const StepPtr& a_left, const StepPtr& a_right) { return a_left->order < a_right->order; });
	// The maps that the steps use or the cloud renderer reads. An idle one of a ping-pong pair would enter the graph with no state.
	const auto add = [&](const std::shared_ptr<Twin>& a_twin) {
		if (a_twin && Twins().contains(a_twin->resource.get()) && next->twinSet.insert(a_twin.get()).second)
			next->twins.push_back(a_twin);
	};
	for (const auto& step : next->steps) {
		for (const auto& twin : step->twins)
			add(twin);
		add(step->mipsTexture);
	}
	for (const auto& [_, twin] : s_inputTwins)
		add(twin);
	// Observing an equal set again would restage the pending revision every frame, and it would never be adopted.
	if (const auto& last = state.observedSet; last && last->steps == next->steps && last->twinSet == next->twinSet)
		return;
	logger::info("[ORG] Physical Sky cloud maps: a step set of {} steps and {} twins for the next revision", next->steps.size(), next->twins.size());
	state.observedSet = next;
	state.stepSet.Observe(StepSetKey(std::move(next)));
}

bool CloudInputs::Gather(const PhysicalSky& a_feature, Inputs& a_out)
{
	a_out = {};
	static Util::ReasonLog s_reasons("[ORG] Physical Sky clouds: no clouds this frame", spdlog::level::warn);
	s_inputTwins.clear();
	s_inputImports.clear();
	const auto fail = [](const char* a_reason) {
		s_reasons.Report(a_reason);
		return false;
	};
	auto& maps = CloudMaps::Get();
	if (!maps.IsActive())
		return fail("the cloud maps are not on the render graph");
	bool ok = true;
	const auto& settings = a_feature.settings;
	a_out.shapeNoise = HandleOf(a_feature.baseShapeNoise, ok);
	a_out.profileLut = HandleOf(a_feature.cloudProfileLutSrv.get(), ok);
	a_out.adjustmentLut = HandleOf(a_feature.cloudAdjustmentLut, ok);
	const auto ndf = a_feature.ndfManager.GetNdf();
	if (!ndf)
		return fail("the cloud map is not generated yet");
	a_out.ndfHeight = HandleOf(ndf.height, ok);
	a_out.ndfModeling = HandleOf(ndf.modeling, ok);
	const auto& noise = a_feature.ndfManager.GetNoiseInputs();
	for (std::size_t i = 0; i < a_out.middleNoise.size(); ++i)
		a_out.middleNoise[i] = HandleOf(noise[i + 1], ok);
	if (settings.cloudLayer.middle.enabled)
		a_out.middleWeather = HandleOf(a_feature.midCloudMapManager.Weather(), ok);
	if (settings.cloudLayer.cirrus.enabled) {
		const auto cirrus = a_feature.cirrusMapManager.GetTextures();
		if (cirrus) {
			a_out.cirrusWeather = HandleOf(cirrus.weather, ok);
			a_out.cirrusPatterns = HandleOf(cirrus.patterns, ok);
		}
	}
	const auto local = a_feature.localNdfManager.GetTextures();
	a_out.localHeight = HandleOf(local.height, ok);
	a_out.localModeling = HandleOf(local.modeling, ok);
	a_out.localMaximum = HandleOf(a_feature.localNdfManager.GetMaximum(), ok);
	a_out.stormHeight = HandleOf(a_feature.cloudStormManager.Height(), ok);
	a_out.stormModeling = HandleOf(a_feature.cloudStormManager.Modeling(), ok);
	const auto& voxel = a_feature.voxelCloudManager;
	if (!voxel.Clouds().Empty()) {
		const auto& bindings = voxel.Bindings();
		for (std::uint32_t i = 0; i < VoxelCloudManager::kAssetSlots; ++i) {
			a_out.voxelModeling[i] = HandleOf(bindings[i], ok);
			a_out.voxelDistance[i] = HandleOf(bindings[VoxelCloudManager::kAssetSlots + i], ok);
		}
		a_out.voxelNoise = HandleOf(bindings[VoxelCloudManager::kAssetSlots * 2], ok);
		a_out.voxelLighting = HandleOf(voxel.Lighting(), ok);
	}
	// The shaders read one voxel noise volume, and this setting gives it to the NDF clouds.
	if (settings.cloudNoise.useVoxelNoise)
		a_out.voxelNoise = HandleOf(voxel.LoadedNoise(), ok);
	if (!ok)
		return fail("a map or file texture is not on the render graph yet");
	return true;
}
