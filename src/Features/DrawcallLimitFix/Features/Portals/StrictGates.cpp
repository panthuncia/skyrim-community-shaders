// The portal-strict point lights' per-object gate (StrictGates.h): the chain, its verdict per context, and the programs reader.

#include "Features/DrawcallLimitFix/Features/Portals/StrictGates.h"

#include "Features/DrawcallLimitFix/Features/Portals/PortalContextAtlas.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalProgramsCpu.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalViews.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/LiveReads.h"
#include "SceneRenderer/Render/Direct/Cull.h"

#include <algorithm>
#include <utility>

namespace DCLF::Portals
{
	namespace
	{
		constexpr std::size_t kContextEntryWords = sizeof(ContextEntry) / 4;

		/** @brief Process1's compound test on a strict light's room program (no view planes). */
		bool StrictProgramPass(std::span<const std::uint32_t> a_words, std::size_t a_base, std::uint32_t a_program, const float a_centre[3], float a_radius)
		{
			const CheckedWords w{ a_words };
			// No such program, or one without operators, gates nothing.
			if (a_program >= w[a_base + kPortalSetBytes / 4] || w[a_base + kPortalHeaderBytes / 4 + std::size_t(a_program) * (kPortalDirectoryBytes / 4) + 1] == 0u)
				return true;
			return PortalProgramWalk(a_words, a_base, a_program, a_centre, a_radius);
		}
	}

	ProgramWords::ProgramWords(std::span<const std::uint32_t> a_words) :
		words(a_words)
	{
		if (words.size() >= kPortalHeaderBytes / 4) {
			count = words[kPortalSetBytes / 4];
			// A directory that does not fit is no program at all.
			if (kPortalHeaderBytes / 4 + std::size_t(count) * (kPortalDirectoryBytes / 4) > words.size())
				count = 0;
		}
	}

	const std::uint32_t* ProgramWords::Entry(std::uint32_t a_program) const
	{
		return a_program < count ? words.data() + kPortalHeaderBytes / 4 + std::size_t(a_program) * (kPortalDirectoryBytes / 4) : nullptr;
	}

	bool ProgramWords::Reached(std::uint32_t a_program) const
	{
		const auto* entry = Entry(a_program);
		return entry && (entry[0] & kPortalReached);
	}

	bool ProgramWords::HasOps(std::uint32_t a_program) const
	{
		const auto* entry = Entry(a_program);
		return entry && entry[1] != 0;
	}

	bool GateFactsOf(const void* a_object, ScenePublish::GateFacts& a_out)
	{
		using ScenePublish::ChainState;
		a_out.chain.clear();
		a_out.gates.clear();
		if (!a_object)
			return false;
		const auto state = ScenePublish::GateFactsOf(a_object, a_out);
		if (state != ChainState::Unknown)
			return state != ChainState::Pending;
		// The callers hold a_object (a listed fade root, or a table's geometry); only a logged or fatal miss names it.
		Engine::LiveReads::NoteMiss(Engine::LiveReads::Miss::PortalChain, a_object, [&] {
			return Engine::LiveReads::Describe(static_cast<const RE::NiAVObject*>(a_object), "portal chain");  // lifetime-ok: held by the caller, a diagnostic at a logged miss
		});
		return false;
	}

	void ChainOf(const void* a_object, GateChain& a_out)
	{
		using ScenePublish::GateNode;
		a_out.clear();
		thread_local ScenePublish::GateFacts facts;
		if (!Portals::GateFactsOf(a_object, facts))
			return;
		for (const auto& gate : facts.gates)
			switch (gate.kind) {
			case GateNode::Kind::Room:
				a_out.push_back({ GateLink::kRoom, gate.node, PortalViews::Get().ProgramOfRoom(gate.node), gate.cullingMode });
				break;
			case GateNode::Kind::Shared:
				a_out.push_back({ GateLink::kShared, gate.node });
				break;
			case GateNode::Kind::MultiBound:
				if (gate.cullingMode == static_cast<std::uint8_t>(RE::BSCullingProcess::BSCPCullingType::kAllPass))
					a_out.push_back({ GateLink::kAllPass, gate.node });
				else if (gate.shape)
					a_out.push_back({ GateLink::kShape, gate.node });
				break;
			}
		std::reverse(a_out.begin(), a_out.end());
	}

	GateVerdict Evaluate(std::span<const GateLink> a_chain, const Context& a_context)
	{
		// Process1 from the request's mode 4, the node types' OnVisible on the way down.
		const ProgramWords programs(a_context.programs);
		GateVerdict verdict;
		std::uint32_t mode = 4, program = kPortalNoProgram;
		for (const auto& link : a_chain) {
			switch (link.kind) {
			case GateLink::kAllPass:
				if (mode != 3)
					mode = 1;
				break;
			case GateLink::kShape:
				if (mode != 1 && mode != 3 && mode != 4)
					verdict.unmodelled = true;
				break;
			case GateLink::kRoom:
				{
					const bool reached = link.program != kPortalNoProgram && programs.Reached(link.program);
					if (!reached && mode != 1 && mode != 3)
						return { false, false, verdict.unmodelled, kPortalNoProgram };
					if (link.roomMode != 1 && link.roomMode != 3)
						program = reached ? link.program : kPortalNoProgram;
					if (mode != 3 && mode != 4)
						mode = link.roomMode;
					break;
				}
			case GateLink::kShared:
				{
					const auto& shared = a_context.sharedNodes;
					const bool reached = std::find(shared.begin(), shared.end(), link.node) != shared.end();
					if (!reached && mode != 1 && mode != 3)
						return { false, false, verdict.unmodelled, kPortalNoProgram };
					program = kPortalNoProgram;
					break;
				}
			}
		}
		if (mode == 2)
			return { false, false, verdict.unmodelled, kPortalNoProgram };
		verdict.untested = mode == 1;
		// Process1's compound test: the room's frustum with operators, outside mode 3.
		verdict.program = !verdict.untested && mode != 3 && program != kPortalNoProgram && programs.HasOps(program) ? program : kPortalNoProgram;
		return verdict;
	}

	std::uint32_t GateWord(std::span<const GateLink> a_chain, const Context& a_context)
	{
		if (a_context.kind != Context::Kind::PointLight || !a_context.strict)
			return kPortalNoProgram;
		const auto verdict = Evaluate(a_chain, a_context);
		return verdict.open ? verdict.program : kGateClosed;
	}

	bool StrictGateRejectsCpu(const Direct::StrictGates& a_gates, std::uint32_t a_context, std::uint32_t a_object, const float a_centre[3], float a_radius)
	{
		const CheckedWords gates{ a_gates.gates }, atlas{ a_gates.atlas };
		if (a_gates.gates.size() < kGateHeaderWords || a_gates.atlas.size() < 4 || a_gates.objectGates.empty())
			return false;
		// A publication of another atlas, or a context it does not hold, gates nothing.
		const std::uint32_t gateCount = gates[0], contexts = gates[1];
		if (gates[2] != atlas[2] || gates[3] != atlas[3] || a_context >= contexts || a_context >= atlas[0] || gateCount == 0u)
			return false;
		std::uint32_t gate = a_object < a_gates.objectGates.size() ? a_gates.objectGates[a_object] : 0u;
		gate = gate < gateCount ? gate : 0u;
		const std::uint32_t verdict = gates[kGateHeaderWords + std::size_t(gate) * contexts + a_context];
		if (verdict == kGateClosed)
			return true;
		if (verdict == kPortalNoProgram)
			return false;
		// ContextEntry::programsBase: absolute bytes into the atlas.
		const std::uint32_t baseBytes = atlas[4 + std::size_t(a_context) * kContextEntryWords + 6];
		return !StrictProgramPass(a_gates.atlas, baseBytes / 4, verdict, a_centre, a_radius);
	}

	Direct::StrictGates StrictGatesOf(std::span<const std::uint32_t> a_gates, std::span<const std::uint32_t> a_atlas, std::span<const std::uint32_t> a_objectGates,
		std::shared_ptr<const void> a_hold)
	{
		return { a_gates, a_atlas, a_objectGates, &StrictGateRejectsCpu, std::move(a_hold) };
	}
}
