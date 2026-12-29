#pragma once

#include "SceneRenderer/Api/ClassifyInputs.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace SceneRenderer::Extensions
{
	// Grow these before registering or needing more. Each input is one bit in a set.
	inline constexpr std::size_t kClassifyInputSlots = 8;
	inline constexpr std::size_t kClassifyInputNeedSlots = 4;
	// Marks an id as a need, with its need slot in the low bits. A registered input's id is its index.
	inline constexpr std::uint32_t kClassifyInputNeedBit = 0x8000'0000u;

	namespace Detail
	{
		// Per need slot, the bound input, or ~0u which reads false.
		inline std::array<std::uint32_t, kClassifyInputNeedSlots> boundClassifyInputNeeds = [] {
			std::array<std::uint32_t, kClassifyInputNeedSlots> bound{};
			bound.fill(~0u);
			return bound;
		}();
	}

	// The registered input a_input reads: itself, or a need's bound input.
	inline Api::ClassifyInputId ResolvedClassifyInput(Api::ClassifyInputId a_input)
	{
		if (a_input.index == ~0u || !(a_input.index & kClassifyInputNeedBit))
			return a_input;
		const auto slot = a_input.index & ~kClassifyInputNeedBit;
		return { slot < kClassifyInputNeedSlots ? Detail::boundClassifyInputNeeds[slot] : ~0u };
	}

	// Every input's value at once, one bit each by id index.
	struct ClassifyInputSet
	{
		std::uint8_t bits = 0;

		bool On(Api::ClassifyInputId a_input) const
		{
			const auto input = ResolvedClassifyInput(a_input);
			return input.index < kClassifyInputSlots && ((bits >> input.index) & 1u) != 0;
		}

		bool operator==(const ClassifyInputSet&) const = default;
	};
	static_assert(kClassifyInputSlots <= sizeof(ClassifyInputSet::bits) * 8);

	struct ClassifyInputEntry
	{
		std::string name;
		decltype(Api::ClassifyInputContribution::sample) sample = nullptr;
	};
	std::span<const ClassifyInputEntry> RegisteredClassifyInputs();
	// After every install. Binds each need to the input registered under its name.
	void BindClassifyInputNeeds(std::span<const std::string> a_needs);

	// Any thread. From the thread's snapshot if a ClassifyInputsScope is installed, otherwise live.
	ClassifyInputSet SampleClassifyInputs();
	// Any thread. As SampleClassifyInputs takes it. False when its feature is not installed.
	bool ClassifyInputOn(Api::ClassifyInputId a_input);

	// Installs a_inputs on this thread while it lives, so a scene pass's pool work keeps one answer even if the menu switches a feature.
	class ClassifyInputsScope
	{
	public:
		explicit ClassifyInputsScope(const ClassifyInputSet* a_inputs);
		~ClassifyInputsScope();
		ClassifyInputsScope(const ClassifyInputsScope&) = delete;
		ClassifyInputsScope& operator=(const ClassifyInputsScope&) = delete;

	private:
		const ClassifyInputSet* previous;
	};
}
