// Checks of the tripwire handles in a running game. See HandleChecks.h.
#include "Testing/HandleChecks.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "EnginePorts/Tripwire/Tripwire.h"
#	include "Testing/ForeignCall.h"

#	include <detours/detours.h>

#	include <algorithm>
#	include <cstddef>
#	include <cstring>
#	include <memory>
#	include <thread>
#	include <utility>
#	include <vector>

namespace Testing::HandleChecks
{
	namespace
	{
		namespace Tripwire = RenderGraph::Engine::Tripwire;

		using Expect = void (*)(bool, std::string_view, std::string_view);

		void CheckReferences(Expect a_expect)
		{
			auto owner = std::make_shared<int>(0);
			const std::weak_ptr<int> watched = owner;
			const D3D11_BUFFER_DESC desc{ 64, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
			auto buffer = Tripwire::CreateBuffer(desc, { .name = "Testing::HandleChecks", .owner = std::move(owner) });
			std::vector<std::thread> threads;
			for (int thread = 0; thread < 4; ++thread)
				threads.emplace_back([object = buffer.get()] {
					for (int round = 0; round < 20000; ++round) {
						object->AddRef();
						object->Release();
					}
				});
			for (auto& thread : threads)
				thread.join();
			a_expect(buffer->AddRef() == 2 && buffer->Release() == 1, "AddRef", "several threads' references leave another count");
			a_expect(!watched.expired(), "Release", "the owner is gone before the last reference");
			a_expect(buffer.detach()->Release() == 0, "Release", "the last reference does not reach 0");
		}

		constexpr std::string_view kPatched = "IAGetPrimitiveTopology";

		/** @brief A hook of another plugin and the place it keeps the original in. */
		struct Hook
		{
			void* code = nullptr;
			void** original = nullptr;
		};

		/** @brief One of the lab helper's hooks (tools/cs-test/lab/plugin/src/CallHooks.cpp). Empty without the helper. */
		Hook FindHook(const char* a_code, const char* a_original)
		{
			const HMODULE helper = ::GetModuleHandleW(L"!CSTestLab.dll");
			if (!helper)
				return {};
			return { reinterpret_cast<void*>(::GetProcAddress(helper, a_code)), reinterpret_cast<void**>(::GetProcAddress(helper, a_original)) };
		}

		/** @brief CS's own call reads no bind, and a plugin's reads what the plugin bound, whatever code lies between. */
		void CheckCallers(Expect a_expect, ID3D11DeviceContext* a_context, std::string_view a_state)
		{
			D3D11_PRIMITIVE_TOPOLOGY own = D3D11_PRIMITIVE_TOPOLOGY_LINELIST, plugin = D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
			a_context->IAGetPrimitiveTopology(&own);
			(void)ForeignCall::CallContext(a_context, kPatched, &plugin);
			a_expect(own == D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED, kPatched, fmt::format("CS's call is taken for a plugin's {}", a_state));
			a_expect(plugin == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, kPatched, fmt::format("a plugin's call is taken for the engine's {}", a_state));
		}

		/** @brief a_real gets the way to the original function. */
		bool Detour(LONG(WINAPI* a_change)(PVOID*, PVOID), void** a_real, void* a_hook)
		{
			if (DetourTransactionBegin() != NO_ERROR)
				return false;
			DetourUpdateThread(::GetCurrentThread());
			if (a_change(a_real, a_hook) == NO_ERROR && DetourTransactionCommit() == NO_ERROR)
				return true;
			DetourTransactionAbort();
			return false;
		}

		void CheckPatches(Expect a_expect)
		{
			auto* const context = Tripwire::EngineContext();
			const auto names = Tripwire::SlotNames(Tripwire::Kind::DeviceContext);
			const auto slot = static_cast<std::size_t>(std::ranges::find_if(names, [](const char* a_name) { return std::string_view(a_name) == kPatched; }) - names.begin());
			const auto slotHook = FindHook("CSTestLab_SlotHook", "CSTestLab_SlotOriginal");
			const auto detourHook = FindHook("CSTestLab_DetourHook", "CSTestLab_DetourOriginal");
			if (slot == names.size() || !slotHook.code || !slotHook.original || !detourHook.code || !detourHook.original)
				return a_expect(false, kPatched, "the lab helper has no hooks for this test: build tools/cs-test/lab/plugin");
			(void)ForeignCall::CallContext(context, "IASetPrimitiveTopology", D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
			CheckCallers(a_expect, context, "without a hook");

			// An overlay gives the object a changed copy of its vtable.
			auto& table = *reinterpret_cast<void***>(context);
			static std::vector<void*> s_copy;  // stays, for a thread that still reads it
			s_copy.assign(table, table + names.size());
			*slotHook.original = std::exchange(s_copy[slot], slotHook.code);
			void** const own = std::exchange(table, s_copy.data());
			a_expect(Tripwire::IsHandle(context), "IsHandle", "the engine's context is not recognised with a copied vtable");
			CheckCallers(a_expect, context, "through a patched slot");
			table = own;

			// Or it changes the method's code.
			*detourHook.original = own[slot];
			if (Detour(&DetourAttach, detourHook.original, detourHook.code)) {
				CheckCallers(a_expect, context, "through a detour");
				a_expect(Detour(&DetourDetach, detourHook.original, detourHook.code), kPatched, "the test's detour stays");
			} else {
				a_expect(false, kPatched, "the test's detour could not be set");
			}
			CheckCallers(a_expect, context, "after the hooks went");
			(void)ForeignCall::CallContext(context, "ClearState");
		}
	}

	void Run(Expect a_expect)
	{
		CheckReferences(a_expect);
		CheckPatches(a_expect);
	}
}

#endif
