// The test commands "imagespace.printscreen" and "imagespace.save": what the keyboard and the engine's own saves ask for. "imagespace.effects" logs
// what the engine's effect and blend objects hold, to compare game versions with each other and with CS's own tables.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "EnginePorts/ImageSpace/Core.h"
#	include "EnginePorts/ImageSpace/Draws.h"
#	include "EnginePorts/ImageSpace/NativeSteps.h"
#	include "Testing/Testing.h"

#	include <array>
#	include <cstddef>
#	include <cstdint>
#	include <string>

namespace Testing::Providers
{
	namespace
	{
		namespace ImageSpace = RenderGraph::Engine::ImageSpace;

		/** @brief The effect's macros in the engine's order, and the byte offset of each pixel constant. */
		std::string DescribeEffect(const RE::BSImagespaceShader& a_shader)
		{
			std::array<RE::BSImagespaceShader::ShaderMacro, 128> macros{};
			const_cast<RE::BSImagespaceShader&>(a_shader).GetShaderMacros(macros.data());
			std::string text = "macros";
			for (const auto& macro : macros) {
				if (!macro.name)
					break;
				text += fmt::format(" {}={}", macro.name, macro.definition ? macro.definition : "");
			}
			const auto* base = reinterpret_cast<const std::byte*>(&a_shader);
			const auto count = *reinterpret_cast<const std::uint32_t*>(base + 0x160);
			text += fmt::format("; pixel constants {}, own render {}, offsets", count, *reinterpret_cast<const bool*>(base + 0x1A0));
			const auto* pixel = ImageSpace::NativeSteps::PixelShaderOf(a_shader);
			if (!pixel)
				return text + " none (not one pixel shader)";
			for (std::uint32_t row = 0; row < count && row < pixel->constantTable.size(); ++row)
				text += fmt::format(" {}", static_cast<std::uint8_t>(pixel->constantTable[row]) * 4u);
			return text;
		}

		bool LogEffects(const std::string&, std::string&)
		{
			for (std::size_t i = 0; i < ImageSpace::kEffects.size(); ++i) {
				if (ImageSpace::kEffects[i].own)
					continue;
				const auto* shader = ImageSpace::ShaderOf(i);
				logger::info("[TEST] imagespace effect {}: {}", ImageSpace::kEffects[i].effectName, shader ? DescribeEffect(*shader) : "not made");
			}
			for (const auto blend : ImageSpace::kShapeBlends) {
				D3D11_BLEND_DESC desc{};
				const bool made = ImageSpace::BlendDescOf(blend, desc);
				const auto& target = desc.RenderTarget[0];
				logger::info("[TEST] imagespace blend {:#010x}: made {}, coverage {}, independent {}, enable {}, colour {} {} {}, alpha {} {} {}, mask {:#x}", blend, made,
					desc.AlphaToCoverageEnable, desc.IndependentBlendEnable, target.BlendEnable, static_cast<int>(target.SrcBlend), static_cast<int>(target.DestBlend),
					static_cast<int>(target.BlendOp), static_cast<int>(target.SrcBlendAlpha), static_cast<int>(target.DestBlendAlpha), static_cast<int>(target.BlendOpAlpha),
					target.RenderTargetWriteMask);
			}
			return true;
		}
	}

	void RegisterImageSpace()
	{
		RegisterFeatureCommand("imagespace", "effects", LogEffects);
		RegisterFeatureCommand("imagespace", "printscreen", [](const std::string&, std::string& a_error) {
			auto* controls = RE::MenuControls::GetSingleton();
			if (!controls || !controls->screenshotHandler)
				return Refuse(a_error, "no screenshot handler");
			controls->screenshotHandler->screenshotQueued = true;
			return true;
		});
		RegisterFeatureCommand("imagespace", "save", [](const std::string& a_arg, std::string& a_error) {
			// The save request pump's codes (SE 34859 / AE 35769 queues one): QuickSaveLoadHandler's quicksave, the autosave handler's.
			const std::uint32_t code = a_arg == "quick" ? 0xF0000200u : a_arg == "auto" ? 0xF0000040u :
			                                                                              0u;
			auto* manager = RE::BGSSaveLoadManager::GetSingleton();
			if (!code || !manager)
				return Refuse(a_error, "not quick or auto, or no save manager");
			using Queue = void (*)(RE::BGSSaveLoadManager*, std::uint32_t);
			reinterpret_cast<Queue>(REL::RelocationID(34859, 35769).address())(manager, code);
			return true;
		});
	}
}

#endif
