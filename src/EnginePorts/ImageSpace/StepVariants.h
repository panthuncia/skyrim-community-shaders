#pragma once

// A step's variant packs the choices made late (a parity, a level, a form, the targets of a call) into 16 bits. The builds, the hooks and the native
// steps all use these encoders. A key compares its scope and effect too, so a variant only has to be unique among one effect's steps in one scope:
// kTaaRouted, kTonemapPosted and kDofRouted are the same bit. No engine types.

#include <cstdint>

namespace RenderGraph::Engine::ImageSpace
{
	/**
	* @brief The end-of-frame effects by their place in ImageSpaceManager::effects, which is their draw order and their bit in the slot masks. From
	* kDepthOfField on they draw after the tonemap when the frame uses the LDR target.
	*/
	namespace Slot
	{
		inline constexpr std::uint32_t kWorldMap = 0;
		inline constexpr std::uint32_t kRefraction = 1;
		inline constexpr std::uint32_t kFxaa = 2;
		inline constexpr std::uint32_t kDepthOfField = 3;
		inline constexpr std::uint32_t kUnused = 4;  // no effect in the engine
		inline constexpr std::uint32_t kRadialBlur = 5;
		inline constexpr std::uint32_t kFullScreenBlur = 6;
		inline constexpr std::uint32_t kGetHit = 7;
		inline constexpr std::uint32_t kCount = 8;

		// Two rows of blur effects, one entry a radius. The full-screen blur and get hit draw with the first.
		inline constexpr std::uint32_t kFirstBlur = 9;
		inline constexpr std::uint32_t kFirstBloomBlur = 0x17;
		inline constexpr std::uint32_t kHdr = 0x1e;  // adaptation and the tonemap

		constexpr bool AfterTonemap(std::uint32_t a_slot) { return a_slot >= kDepthOfField && a_slot < kCount; }
	}

	namespace Variant
	{
		// The RenderWorld scopes (WorldSteps.cpp).

		/** @brief The normals target's parity. */
		constexpr std::uint16_t Parity(std::uint32_t a_parity) { return static_cast<std::uint16_t>(a_parity); }

		/** @brief The ray march over the downsampled mask, which only the raster downsample (divider 2 or 3) leaves. */
		inline constexpr std::uint16_t kRayMarchMask = 2;

		/**
		* @brief The history it writes in bit 0, the normals parity in bit 1. The normals swap only while SSR runs and by snapshot, the history every
		* render.
		*/
		constexpr std::uint16_t WaterBlend(std::uint32_t a_history, std::uint32_t a_normals)
		{
			return static_cast<std::uint16_t>((a_history & 1u) | ((a_normals & 1u) << 1));
		}

		/** @brief The normals parity in bit 0, the history it writes in bit 1. */
		constexpr std::uint16_t SaoRawAo(std::uint32_t a_normals, std::uint32_t a_history)
		{
			return static_cast<std::uint16_t>(a_normals | (a_history << 1));
		}

		/** @brief The history it reads, in SaoRawAo's bit. */
		constexpr std::uint16_t SaoBlurH(std::uint32_t a_history) { return static_cast<std::uint16_t>(a_history << 1); }

		/** @brief Of a raw AO or horizontal blur variant. */
		constexpr std::uint32_t SaoHistory(std::uint16_t a_variant) { return (a_variant >> 1) & 1u; }

		/**
		* @brief The form in the high byte (0 SAO, 1 SAO and fog, 2 fog), whether it reads the blurred reflections in bit 1, the normals parity in
		* bit 0.
		*/
		constexpr std::uint16_t SaoComposite(std::uint32_t a_form, bool a_blurred, std::uint32_t a_normals)
		{
			return static_cast<std::uint16_t>((a_form << 8) | ((a_blurred ? 1u : 0u) << 1) | a_normals);
		}

		constexpr std::uint32_t SaoCompositeForm(std::uint16_t a_variant) { return a_variant >> 8; }
		constexpr bool SaoCompositeBlurred(std::uint16_t a_variant) { return ((a_variant >> 1) & 1u) != 0; }
		static_assert(SaoHistory(SaoRawAo(1, 0)) == 0 && SaoHistory(SaoRawAo(0, 1)) == 1 && SaoHistory(SaoBlurH(1)) == 1);
		static_assert(SaoCompositeForm(SaoComposite(2, false, 1)) == 2 && !SaoCompositeBlurred(SaoComposite(2, false, 1)) && SaoCompositeBlurred(SaoComposite(0, true, 0)));

		// The post chain (ChainSteps.cpp).

		constexpr std::uint16_t InOut(std::int32_t a_in, std::int32_t a_out)
		{
			return static_cast<std::uint16_t>(((a_in & 0x7f) << 8) | (a_out & 0xff));
		}

		/** @brief The read target an InOut variant names. For MenuCopy variants only: MenuParity's bit is not masked. */
		constexpr std::int32_t InOf(std::uint16_t a_variant) { return a_variant >> 8; }
		static_assert(InOf(InOut(127, 255)) == 127 && InOf(InOut(0, 255)) == 0);

		/**
		* @brief A draw inside the full-screen blur's or get hit's slot, by the occurrence of its shader there (0 to 7), and whether it blends. Bit
		* 10 marks an inner draw, so none shares a key with a slot's own draws.
		*/
		constexpr std::uint16_t Inner(std::uint32_t a_slot, std::uint32_t a_occurrence, bool a_blended)
		{
			return static_cast<std::uint16_t>((a_blended ? 0x8000u : 0u) | (a_occurrence & 7u) << 12 | (a_slot == Slot::kGetHit ? 0x800u : 0u) | 0x400u);
		}
		static_assert([] {
			const auto key = [](std::uint32_t a_n) { return Inner(a_n & 8 ? Slot::kGetHit : Slot::kFullScreenBlur, a_n & 7, a_n >= 16); };
			for (std::uint32_t a = 0; a < 32; ++a)
				for (std::uint32_t b = 0; b < a; ++b)
					if (!key(b) || key(a) == key(b))
						return false;
			return true;
		}(),
			"every inner draw has a key of its own");

		/** @brief Only the last level carries a_parity, which picks the adapted target it writes. */
		constexpr std::uint16_t Luminance(std::uint32_t a_level, std::uint32_t a_levels, std::uint32_t a_parity)
		{
			return static_cast<std::uint16_t>(a_level + 1 == a_levels ? (a_level | (1u << 8) | (a_parity << 9)) : a_level);
		}
		static_assert(Luminance(5, 7, 0) == Luminance(5, 7, 1) && Luminance(6, 7, 0) != Luminance(6, 7, 1) && Luminance(6, 7, 0) != Luminance(6, 8, 0));

		/** @brief The luminance parity whose adapted target it reads. The blur has variant 0. */
		constexpr std::uint16_t BrightPass(std::uint32_t a_parity) { return static_cast<std::uint16_t>(a_parity); }

		constexpr std::uint16_t Tonemap(std::uint32_t a_parity) { return static_cast<std::uint16_t>(a_parity << 15); }

		/** @brief The history it writes in bit 15, the normals parity in bit 14. */
		constexpr std::uint16_t Taa(std::uint32_t a_history, std::uint32_t a_normals)
		{
			return static_cast<std::uint16_t>((a_history << 15) | (a_normals << 14));
		}

		/** @brief The parity in bit 15 of a TAA, tonemap or menu variant. */
		constexpr std::uint32_t HighParity(std::uint16_t a_variant) { return (a_variant >> 15) & 1u; }

		/** @brief ChainRoute's form: the tonemap writes the LDR scratch, and TAA reads it. */
		inline constexpr std::uint16_t kTonemapRouted = 1u << 14;
		inline constexpr std::uint16_t kTaaRouted = 1u << 13;
		/** @brief The tonemap that reads the scene Post Processing's chain left in ChainSteps::posted. */
		inline constexpr std::uint16_t kTonemapPosted = 1u << 13;
		/** @brief ChainRoute's form after the tonemap: the downsample and composites read the LDR scratch. */
		inline constexpr std::uint16_t kDofRouted = 1u << 13;

		/** @brief Refraction from kMAIN straight into the display colour (ChainKey::refractionDirect). */
		inline constexpr std::uint16_t kRefractionDirect = 1;

		// The pre-depth stage's water steps (StartSteps.cpp).

		/** @brief Its slot in the frame's sequence (DisplacementSlotTarget). */
		constexpr std::uint16_t Displacement(std::uint32_t a_slot)
		{
			return static_cast<std::uint16_t>(a_slot);
		}

		// The menu composites (MenuSteps.cpp).

		/** @brief A menu scene's tonemap or TAA UI draw: the parity in bit 15 and the targets (InOut). */
		constexpr std::uint16_t MenuParity(std::uint32_t a_parity, std::int32_t a_in, std::int32_t a_out)
		{
			return static_cast<std::uint16_t>((a_parity << 15) | InOut(a_in, a_out));
		}
		static_assert(HighParity(MenuParity(0, 127, 255)) == 0 && HighParity(MenuParity(1, 0, 0)) == 1 && HighParity(Taa(0, 1)) == 0 && HighParity(Taa(1, 0)) == 1 &&
					  HighParity(Tonemap(1)) == 1);
	}
}
