// Foliage feature registration.

#include "Features/DrawcallLimitFix/Features/Foliage/Foliage.h"

#include "EnginePorts/Textures/GpuTextures.h"
#include "State.h"

namespace DCLF::Features::Foliage
{
	namespace
	{
		// Must match FoliageSamplers in Common/DCLFObjects.hlsli.
		struct SamplerTable
		{
			// An engine sampler's index, then from bit 16 that of its twin with the bias. 0 for a sampler the engine has not made.
			std::array<std::uint32_t, GpuTextures::kEngineSamplerCount> twins{};
			float gradientScale = 1.0f;  // the bias the twins leave out
			std::uint32_t padding[3]{};
		};
		static_assert(sizeof(SamplerTable) == 96);

		// Compute has no SampleBias, and a gradient scaled by the bias is not the same: some GPUs then also take the anisotropic samples
		// closer together. A sampler's own bias acts as SampleBias does on every GPU.
		std::span<const std::byte> Samplers()
		{
			static SamplerTable table;
			// The twins are never freed, so they come in steps. The rest of the bias, at most half a step, is in the gradients.
			constexpr float kStep = 1.0f / 16.0f;
			const float bias = globals::state->lastSharedData.MipBias;
			const float stepped = std::round(bias / kStep) * kStep;
			auto& textures = GpuTextures::Get();
			const auto& biased = textures.BiasedSamplers(stepped);
			for (std::uint32_t i = 0; i < table.twins.size(); ++i) {
				const std::uint32_t plain = textures.Sampler(i / 5, i % 5);
				table.twins[i] = plain == GpuTextures::kInvalid || biased[i] == GpuTextures::kInvalid ? 0u : plain | (biased[i] << 16);
			}
			table.gradientScale = std::exp2(bias - stepped);
			return std::as_bytes(std::span(&table, 1));
		}

		void Install(Api::InstallContext& a_context)
		{
			RegisterPasses(a_context);
			a_context.RegisterFrameData({ .name = "foliage samplers", .textureRegister = kSamplersRegister, .stride = 16, .elements = sizeof(SamplerTable) / 16, .contents = &Samplers });
		}
	}

	Api::Feature Feature()
	{
		return { "foliage", &Install };
	}
}
