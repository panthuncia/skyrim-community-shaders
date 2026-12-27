#include "HookSites.h"

#include "EnginePorts/CodeCheck.h"

#include <cstring>
#include <vector>

namespace SceneRenderer::HookSites
{
	namespace
	{
		struct State
		{
			std::vector<std::string> conflicts;
			std::size_t checked = 0;
		};
		State& Get()
		{
			static State state;
			return state;
		}

		void Conflict(std::string_view a_name, std::string a_why)
		{
			Get().conflicts.push_back(fmt::format("{}: {}", a_name, a_why));
		}

		using ::RenderGraph::Engine::CodeCheck::BranchTarget;
		using ::RenderGraph::Engine::CodeCheck::ModuleAt;

		// In the game's .text, so an engine function and not another module's hook.
		bool InGame(std::uintptr_t a_address) { return ::RenderGraph::Engine::CodeCheck::InGameCode(a_address); }

		constexpr DWORD kExecutable = PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
		constexpr DWORD kReadable = kExecutable | PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY;

		// The report reads wherever a byte pattern points, so check first. A pattern found by chance must not crash the game.
		bool Accessible(std::uintptr_t a_address, std::size_t a_size, DWORD a_protections)
		{
			const auto end = a_address + a_size;
			while (a_address < end) {
				MEMORY_BASIC_INFORMATION info{};
				if (!VirtualQuery(reinterpret_cast<LPCVOID>(a_address), &info, sizeof(info)) || info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) || !(info.Protect & a_protections))
					return false;
				a_address = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
			}
			return true;
		}

		// Resolve, checking before each read. 0 when the path leaves code or does not end in a few hops.
		std::uintptr_t ResolveChecked(std::uintptr_t a_address)
		{
			for (int hop = 0; hop < 4; ++hop) {
				if (!Accessible(a_address, 6, kExecutable))
					return 0;
				const auto* bytes = reinterpret_cast<const std::uint8_t*>(a_address);
				if (bytes[0] == 0xE9)
					a_address = BranchTarget(a_address);
				else if (bytes[0] == 0xFF && bytes[1] == 0x25) {
					std::int32_t displacement = 0;
					std::memcpy(&displacement, bytes + 2, sizeof(displacement));
					const auto slot = a_address + 6 + static_cast<std::intptr_t>(displacement);
					if (!Accessible(slot, sizeof(a_address), kReadable))
						return 0;
					std::memcpy(&a_address, reinterpret_cast<const void*>(slot), sizeof(a_address));
				} else
					return a_address;
			}
			return 0;
		}

		std::string HexBytes(std::uintptr_t a_begin, std::uintptr_t a_end, std::uintptr_t a_marked = 0)
		{
			std::string out;
			for (auto address = a_begin; address < a_end; ++address) {
				if (!out.empty())
					out += ' ';
				const auto text = Accessible(address, 1, kReadable) ? fmt::format("{:02X}", *reinterpret_cast<const std::uint8_t*>(address)) : std::string("??");
				out += address == a_marked ? fmt::format("[{}]", text) : text;
			}
			return out;
		}

		struct NearbyJump
		{
			const char* kind = nullptr;
			std::size_t length = 0;
			std::uintptr_t target = 0;
		};

		// The call or jump whose encoding starts at a_address, if any.
		NearbyJump JumpAt(std::uintptr_t a_address)
		{
			constexpr std::size_t kLongest = 13;
			if (!Accessible(a_address, kLongest, kReadable))
				return {};
			const auto* bytes = reinterpret_cast<const std::uint8_t*>(a_address);
			if (bytes[0] == 0xE8 || bytes[0] == 0xE9)
				return { bytes[0] == 0xE8 ? "CALL rel32" : "JMP rel32", 5, BranchTarget(a_address) };
			if (bytes[0] == 0xFF && (bytes[1] == 0x15 || bytes[1] == 0x25)) {
				std::int32_t displacement = 0;
				std::memcpy(&displacement, bytes + 2, sizeof(displacement));
				const auto slot = a_address + 6 + static_cast<std::intptr_t>(displacement);
				if (!Accessible(slot, sizeof(std::uintptr_t), kReadable))
					return {};
				std::uintptr_t target = 0;
				std::memcpy(&target, reinterpret_cast<const void*>(slot), sizeof(target));
				// Displacement 0 means the target's 8 bytes follow inline as part of the patch.
				return { bytes[1] == 0x15 ? "CALL [rip]" : "JMP [rip]", displacement == 0 ? 14u : 6u, target };
			}
			// mov reg, imm64 then call or jmp reg: 48 B8+r imm64 FF D0+r / E0+r, or 49 B8+r imm64 41 FF D0+r / E0+r for r8-r15.
			if ((bytes[0] == 0x48 || bytes[0] == 0x49) && bytes[1] >= 0xB8 && bytes[1] <= 0xBF) {
				const std::uint8_t reg = bytes[1] - 0xB8;
				const std::size_t branch = bytes[0] == 0x49 ? 11 : 10;
				if ((bytes[0] == 0x48 || bytes[10] == 0x41) && bytes[branch] == 0xFF && (bytes[branch + 1] == 0xD0 + reg || bytes[branch + 1] == 0xE0 + reg)) {
					std::uintptr_t target = 0;
					std::memcpy(&target, bytes + 2, sizeof(target));
					return { bytes[branch + 1] >= 0xE0 ? "JMP imm64" : "CALL imm64", branch + 2, target };
				}
			}
			return {};
		}

		// Log what a person needs to tell a patch from a wrong address: the game version, the site's address and bytes, and each branch
		// around it that leaves the game's code. The site can sit inside a patch that starts before it.
		void LogSite(std::string_view a_name, std::uintptr_t a_site)
		{
			constexpr std::uintptr_t kReach = 32;
			constexpr int kMostJumps = 8;
			const auto& game = REL::Module::get();
			logger::error("[DCLF] hook conflict at {}: game {}, address {:#x} (module offset {:#x})", a_name, game.version().string("."), a_site, a_site - game.base());
			logger::error("[DCLF]   bytes from 32 before the site, the site's in brackets: {}", HexBytes(a_site - kReach, a_site + kReach, a_site));
			int jumps = 0;
			for (auto address = a_site - kReach; address < a_site + kReach && jumps < kMostJumps; ++address) {
				const auto jump = JumpAt(address);
				const auto leads = jump.kind ? ResolveChecked(jump.target) : 0;
				if (!leads || reinterpret_cast<std::uintptr_t>(ModuleAt(leads)) == game.base())
					continue;
				++jumps;
				const bool covers = address <= a_site && a_site < address + jump.length;
				const auto offset = static_cast<std::intptr_t>(address) - static_cast<std::intptr_t>(a_site);
				logger::error("[DCLF]   at site{:+d}: {} to {}{}{}", offset, jump.kind, ModuleOf(leads), covers ? ", covering the site" : "",
					ModuleAt(leads) ? std::string{} : fmt::format(", which starts {}", HexBytes(leads, leads + 32)));
			}
			if (!jumps)
				logger::error("[DCLF]   no call or jump near the site leaves the game's code");
		}

		void SiteConflict(std::string_view a_name, std::uintptr_t a_site, std::string a_why)
		{
			Conflict(a_name, std::move(a_why));
			if (a_site)
				LogSite(a_name, a_site);
		}

		// Empty when a_site is a rel32 branch with a_opcode (0xE8 CALL, 0xE9 JMP), else why not.
		std::string Branch(std::uintptr_t a_site, std::uint8_t a_opcode)
		{
			if (!a_site)
				return "its address is not known on this runtime";
			const auto opcode = *reinterpret_cast<const std::uint8_t*>(a_site);
			if (opcode == a_opcode)
				return {};
			const auto* expected = a_opcode == 0xE8 ? "CALL rel32" : "JMP rel32";
			if (opcode == 0xE8 || opcode == 0xE9)
				return fmt::format("not a {} (opcode {:02X}: patched inline, by {})", expected, opcode, BranchTargetModule(a_site));
			return fmt::format("not a {} (opcode {:02X}: unexpected code, the log's next lines have the site's bytes)", expected, opcode);
		}

		// Whether a_address is the engine's a_engine (through jumps), or with 0 any function in the game's code.
		bool EngineTarget(std::uintptr_t a_address, std::uintptr_t a_engine)
		{
			return a_engine ? a_address == a_engine || Resolve(a_address) == a_engine : InGame(a_address);
		}

		// A branch whose thunk always calls on: the engine's a_target, or another module's hook, which the thunk calls through (logged).
		void ChainedBranch(std::string_view a_name, std::uintptr_t a_site, std::uint8_t a_opcode, std::uintptr_t a_target)
		{
			++Get().checked;
			if (auto why = Branch(a_site, a_opcode); !why.empty())
				SiteConflict(a_name, a_site, std::move(why));
			else if (EngineTarget(BranchTarget(a_site), a_target))
				return;
			else if (::RenderGraph::Engine::CodeCheck::IsHook(BranchTarget(a_site)))
				logger::info("[DCLF] {} is hooked by {}; DCLF's thunk chains onto it", a_name, BranchTargetModule(a_site));
			else
				SiteConflict(a_name, a_site, fmt::format("goes to {:#x}, not the engine's function and not a plugin's hook", BranchTarget(a_site) - REL::Module::get().base()));
		}

		// A branch whose thunk skips it a_when: the engine's a_target, or another module's hook, which is skipped with it (logged once).
		void SkippingBranch(std::string_view a_name, std::uintptr_t a_site, std::uint8_t a_opcode, std::string_view a_when, std::uintptr_t a_target)
		{
			++Get().checked;
			if (auto why = Branch(a_site, a_opcode); !why.empty())
				SiteConflict(a_name, a_site, std::move(why));
			else if (!EngineTarget(BranchTarget(a_site), a_target) && !::RenderGraph::Engine::CodeCheck::NoteSkippedHook("DCLF", a_name, a_site, a_when, "does not run then") &&
					 a_target)
				SiteConflict(a_name, a_site, fmt::format("goes to {:#x}, not the engine's function and not a plugin's hook", BranchTarget(a_site) - REL::Module::get().base()));
		}
	}

	void RequireCall(std::string_view a_name, std::uintptr_t a_site)
	{
		++Get().checked;
		if (auto why = Branch(a_site, 0xE8); !why.empty())
			SiteConflict(a_name, a_site, std::move(why));
	}

	void RequireSkippingCall(std::string_view a_name, std::uintptr_t a_site, std::string_view a_when, std::uintptr_t a_target)
	{
		SkippingBranch(a_name, a_site, 0xE8, a_when, a_target);
	}

	void RequireJump(std::string_view a_name, std::uintptr_t a_site)
	{
		++Get().checked;
		if (auto why = Branch(a_site, 0xE9); !why.empty())
			SiteConflict(a_name, a_site, std::move(why));
	}

	void RequireChainedCall(std::string_view a_name, std::uintptr_t a_site, std::uintptr_t a_target) { ChainedBranch(a_name, a_site, 0xE8, a_target); }

	void RequireSkippingEntry(std::string_view a_name, std::uintptr_t a_function, std::string_view a_when)
	{
		++Get().checked;
		if (!a_function) {
			Conflict(a_name, "its address is not known on this runtime");
			return;
		}
		// A Detours detour relocates a jump it finds at the entry, so it calls on through another module's hook there.
		::RenderGraph::Engine::CodeCheck::NoteSkippedEntry("DCLF", a_name, a_function, a_when);
	}

	void RequireBytes(std::string_view a_name, std::uintptr_t a_site, std::span<const std::uint8_t> a_bytes)
	{
		++Get().checked;
		if (!a_site)
			Conflict(a_name, "its address is not known on this runtime");
		else if (std::memcmp(reinterpret_cast<const void*>(a_site), a_bytes.data(), a_bytes.size()) != 0) {
			const auto opcode = *reinterpret_cast<const std::uint8_t*>(a_site);
			SiteConflict(a_name, a_site, fmt::format("its code is not the engine's (patched{})", opcode == 0xE8 || opcode == 0xE9 ? fmt::format(" by {}", BranchTargetModule(a_site)) : std::string{}));
		}
	}

	void RequireKnown(std::string_view a_name, bool a_known)
	{
		++Get().checked;
		if (!a_known)
			Conflict(a_name, "its address is not known on this runtime");
	}

	void NoteFailed(std::string_view a_name, std::string_view a_why) { Conflict(a_name, std::string(a_why)); }

	std::string Conflicts()
	{
		std::string out;
		for (const auto& conflict : Get().conflicts)
			out += (out.empty() ? "" : "; ") + conflict;
		return out;
	}

	std::size_t Checked() { return Get().checked; }

	std::uintptr_t Resolve(std::uintptr_t a_address)
	{
		// Usually a JMP rel32 into a stub, then the stub's jmp [rip+disp] to the hook.
		return ::RenderGraph::Engine::CodeCheck::FollowJumps(a_address);
	}

	std::string ModuleOf(std::uintptr_t a_address) { return ::RenderGraph::Engine::CodeCheck::ModuleName(a_address); }

	std::string BranchTargetModule(std::uintptr_t a_site) { return ModuleOf(BranchTarget(a_site)); }
}
