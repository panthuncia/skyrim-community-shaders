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

		/** @brief A program's directory entry, or null when the words do not hold it. */
		const std::uint32_t* StrictEntryOf(std::span<const std::uint32_t> a_words, std::uint32_t a_program)
		{
			constexpr std::size_t kHeader = kPortalHeaderBytes / 4, kEntry = kPortalDirectoryBytes / 4;
			if (a_words.size() < kHeader)
				return nullptr;
			const std::uint32_t count = a_words[kPortalSetBytes / 4];
			// A directory that does not fit is no program at all.
			if (a_program >= count || kHeader + std::size_t(count) * kEntry > a_words.size())
				return nullptr;
			return a_words.data() + kHeader + std::size_t(a_program) * kEntry;
		}

		/** @brief Whether a strict light culls object a_object of the bound. Any thread. */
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

	std::uint32_t GateWord(std::span<const GateLink> a_chain, const Context& a_context)
	{
		if (a_context.kind != Context::Kind::PointLight || !a_context.strict)
			return kPortalNoProgram;
		// Process1 from the request's mode 4, the node types' OnVisible on the way down.
		std::uint32_t mode = 4, program = kPortalNoProgram;
		for (const auto& link : a_chain) {
			switch (link.kind) {
			case GateLink::kAllPass:
				if (mode != 3)
					mode = 1;
				break;
			case GateLink::kShape:
				break;
			case GateLink::kRoom:
				{
					const auto* entry = StrictEntryOf(a_context.programs, link.program);
					const bool reached = entry && (entry[0] & kPortalReached);
					if (!reached && mode != 1 && mode != 3)
						return kGateClosed;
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
						return kGateClosed;
					program = kPortalNoProgram;
					break;
				}
			}
		}
		if (mode == 2)
			return kGateClosed;
		if (mode == 1 || mode == 3)
			return kPortalNoProgram;
		// Process1's compound test: the room's frustum with operators.
		const auto* entry = StrictEntryOf(a_context.programs, program);
		return entry && entry[1] != 0 ? program : kPortalNoProgram;
	}

	Direct::StrictGates StrictGatesOf(std::span<const std::uint32_t> a_gates, std::span<const std::uint32_t> a_atlas, std::span<const std::uint32_t> a_objectGates,
		std::shared_ptr<const void> a_hold)
	{
		return { a_gates, a_atlas, a_objectGates, &StrictGateRejectsCpu, std::move(a_hold) };
	}
}
