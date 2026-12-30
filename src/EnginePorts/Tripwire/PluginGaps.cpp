#include "EnginePorts/Tripwire/PluginGaps.h"

#include "EnginePorts/Tripwire/ForeignDraws.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Utils/Logging.h"

namespace RenderGraph::Engine::Tripwire::PluginGaps
{
	void Note(const void* a_caller, const char* a_interface, const char* a_method, const char* a_reason, std::string_view a_detail)
	{
		a_caller = ForeignDraws::JudgedCaller(a_caller);
		if (IsOwnCode(a_caller) || IsGameCode(a_caller))
			return;
		static auto* const seen = new Util::OnceSet;  // never destroyed: plugins may call during shutdown
		if (seen->First(a_caller, a_method, a_reason, a_detail))
			logger::warn("[ORG] plugin calls: {} calls {}::{}{}{}: {} (from {}). Only this call is affected; the plugin's other drawing goes on",
				ModuleNameAt(a_caller), a_interface, a_method, a_detail.empty() ? "" : " ", a_detail, a_reason, DescribeCaller(a_caller));
	}
}
