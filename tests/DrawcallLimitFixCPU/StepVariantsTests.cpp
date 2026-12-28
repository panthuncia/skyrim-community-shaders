// The image space steps' variants: no two draws of a slot share a key, and what an encoder packs comes back.
#include "EnginePorts/ImageSpace/StepVariants.h"

#include <cstdint>
#include <cstdio>
#include <set>

namespace Slot = RenderGraph::Engine::ImageSpace::Slot;
namespace Variant = RenderGraph::Engine::ImageSpace::Variant;

namespace
{
	int failures = 0;
	void Check(bool a_ok, const char* a_what)
	{
		if (!a_ok) {
			std::printf("FAILED: %s\n", a_what);
			++failures;
		}
	}

	void InnerDrawsAreDistinct()
	{
		std::set<std::uint16_t> seen{ 0 };  // 0 is a slot's own draw
		std::size_t draws = 1;
		for (const auto slot : { Slot::kFullScreenBlur, Slot::kGetHit })
			for (std::uint32_t occurrence = 0; occurrence < 8; ++occurrence) {
				seen.insert(Variant::Inner(slot, occurrence, false));
				++draws;
			}
		seen.insert(Variant::Inner(Slot::kFullScreenBlur, 1, true));
		Check(seen.size() == draws + 1, "a slot's inner draws have keys of their own");
	}

	void LuminanceLevelsAreDistinct()
	{
		constexpr std::uint32_t kLevels = 7;
		std::set<std::uint16_t> seen;
		for (std::uint32_t level = 0; level < kLevels; ++level)
			for (std::uint32_t parity = 0; parity < 2; ++parity)
				seen.insert(Variant::Luminance(level, kLevels, parity));
		// Only the last level differs by the parity.
		Check(seen.size() == kLevels + 1, "a luminance level has one key, the last one a key per parity");
	}

	void PackedValuesComeBack()
	{
		for (const std::int32_t in : { 0, 1, 45, 127 })
			for (const std::int32_t out : { 0, 1, 200, 255 })
				Check(Variant::InOf(Variant::InOut(in, out)) == in, "the read target of an InOut");
		for (std::uint32_t normals = 0; normals < 2; ++normals)
			for (std::uint32_t history = 0; history < 2; ++history) {
				Check(Variant::SaoHistory(Variant::SaoRawAo(normals, history)) == history, "the raw AO's history");
				Check(Variant::SaoHistory(Variant::SaoBlurH(history)) == history, "the blur's history");
				Check(Variant::HighParity(Variant::Taa(history, normals)) == history, "TAA's history");
				Check(Variant::HighParity(Variant::Tonemap(history)) == history, "the tonemap's parity");
				Check(Variant::HighParity(Variant::MenuParity(history, 127, 255)) == history, "a menu draw's parity beside its targets");
			}
		for (std::uint32_t form = 0; form < 3; ++form)
			for (const bool blurred : { false, true })
				for (std::uint32_t normals = 0; normals < 2; ++normals) {
					const auto variant = Variant::SaoComposite(form, blurred, normals);
					Check(Variant::SaoCompositeForm(variant) == form && Variant::SaoCompositeBlurred(variant) == blurred, "the SAO composite's form");
				}
	}

	void SlotsAfterTheTonemap()
	{
		Check(!Slot::AfterTonemap(Slot::kFxaa) && Slot::AfterTonemap(Slot::kDepthOfField) && Slot::AfterTonemap(Slot::kGetHit) && !Slot::AfterTonemap(Slot::kCount),
			"the slots from the depth of field to get hit can draw after the tonemap");
	}
}

int main()
{
	InnerDrawsAreDistinct();
	LuminanceLevelsAreDistinct();
	PackedValuesComeBack();
	SlotsAfterTheTonemap();
	return failures ? 1 : 0;
}
