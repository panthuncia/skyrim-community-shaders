#pragma once

// Per-frame and per-object paths read only the resolved data and never call a contributor.

#include "SceneRenderer/Api/Materials.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>

struct ID3D11ShaderResourceView;

namespace RE
{
	class BSShaderMaterial;
}

namespace SceneRenderer
{
	struct MaterialRecord;
	namespace MaterialPort
	{
		struct MaterialSnapshot;
		struct VanillaFrame;
	}
}

namespace SceneRenderer::Extensions
{
	// Grow it before registering more.
	inline constexpr std::size_t kMaterialContributorSlots = 5;
	// MaterialRecord::featureTextures slots, frozen by DCLFObjects.hlsli's DCLFMaterialTextureIndex decode. Contributors' registers fill
	// them in ascending order from slot 0.
	inline constexpr std::uint32_t kFeatureTextureSlots = 18;
	// Across all contributors.
	inline constexpr std::uint32_t kMaterialContributorWitnessWords = 4;
	// A snapshot not of any contributor's class. A class is its contributor's resolved index plus 1.
	inline constexpr std::uint8_t kNoMaterialClass = 0;
	inline constexpr std::uint32_t kNoFeatureTextureRegister = ~0u;

	struct MaterialContributorSample
	{
		bool active = false;
		std::shared_ptr<const void> held;  // shared between frames while unchanged
	};
	// By resolved index. Sampled at the frame's start with the material frame.
	struct MaterialContributorSamples
	{
		std::array<MaterialContributorSample, kMaterialContributorSlots> contributors{};
		std::array<std::uint32_t, kMaterialContributorWitnessWords> words{};

		std::uint32_t ActiveBits() const
		{
			std::uint32_t bits = 0;
			for (std::size_t c = 0; c < contributors.size(); ++c)
				bits |= contributors[c].active ? 1u << c : 0u;
			return bits;
		}
	};

	// What the contributors make of a record depends on this alone.
	struct MaterialContributorWitness
	{
		std::uint32_t active = 0;
		std::array<std::uint32_t, kMaterialContributorWitnessWords> words{};
		bool operator==(const MaterialContributorWitness&) const = default;
	};
	inline MaterialContributorWitness WitnessOf(const MaterialContributorSamples& a_samples) { return { a_samples.ActiveBits(), a_samples.words }; }

	struct MaterialContributorInputs
	{
		const MaterialPort::MaterialSnapshot& snapshot;
		std::uint8_t materialClass = kNoMaterialClass;
		std::uint32_t pass = 0;
		const MaterialPort::VanillaFrame& vanilla;
		const MaterialContributorSamples& samples;
	};
}

namespace SceneRenderer::Api
{
	// On the game thread, in the game half. An inactive contributor is not called this frame. Equal witness words must mean equal records.
	class MaterialContributorFrame
	{
	public:
		MaterialContributorFrame(Extensions::MaterialContributorSample& a_sample, std::span<std::uint32_t> a_words) :
			sample(a_sample), words(a_words) {}

		void SetActive(bool a_active) { sample.active = a_active; }
		void Hold(std::shared_ptr<const void> a_held) { sample.held = std::move(a_held); }
		void Word(std::uint32_t a_index, std::uint32_t a_value)
		{
			if (a_index < words.size())
				words[a_index] = a_value;
		}

	private:
		Extensions::MaterialContributorSample& sample;
		std::span<std::uint32_t> words;
	};

	// What takesPass, covers and evaluate get. Only evaluate has a record to write.
	class MaterialContributorEvaluation
	{
	public:
		MaterialContributorEvaluation(const Extensions::MaterialContributorInputs& a_inputs, std::size_t a_contributor, MaterialRecord* a_out);

		const MaterialPort::MaterialSnapshot& snapshot;
		const MaterialPort::VanillaFrame& vanilla;

		// As BSLightingShader+0x94 would hold it.
		std::uint32_t Pass() const { return inputs.pass; }
		bool Active() const;
		template <class T>
		const T* Held() const
		{
			return static_cast<const T*>(HeldPointer());
		}
		// Snapshot reads. At returns zero past the snapshot's bytes.
		std::uint32_t Feature() const;
		std::uint32_t Size() const;
		std::uint8_t MaterialClass() const { return inputs.materialClass; }
		bool OwnClass() const;
		template <class T>
		T At(std::size_t a_offset) const
		{
			T value{};
			Read(a_offset, &value, sizeof(T));
			return value;
		}
		bool HasTexture(std::uint16_t a_offset) const { return At<const void*>(a_offset) != nullptr; }
		ID3D11ShaderResourceView* View(std::uint16_t a_offset) const;
		// The texture its `textures` callback gave for the register at a_local, or null. A key, never followed.
		const void* OwnTexture(std::uint32_t a_local) const;
		// OwnTexture's view, null while the texture loads.
		ID3D11ShaderResourceView* OwnView(std::uint32_t a_local) const;

		// Record writes, evaluate only. Stage floats use Lighting's StageLayout order. Feature textures go by local index, and extras are dropped.
		void ResetRecord();
		float* VSFloats();
		float* PSFloats();
		void SetFilterMode(std::uint32_t a_slot, std::uint32_t a_mode);
		void BindTexture(std::uint32_t a_slot, ID3D11ShaderResourceView* a_view, std::uint32_t a_addressMode);
		// Takes the material's texture out of a slot, so a projected technique's own texture is read there.
		void ClearTexture(std::uint32_t a_slot);
		void FeatureTexture(std::uint32_t a_local, ID3D11ShaderResourceView* a_view);
		// Bits of MaterialRowHeader::featureFlags, which every contributor shares.
		void SetFeatureFlags(std::uint32_t a_flags);
		// Slot a_slot's texture is the height map of the draw's parallax, in channel a_channel (0 or 3). Its row gets the bounds.
		void SetHeightSource(std::uint32_t a_slot, std::uint32_t a_channel);

	private:
		const Extensions::MaterialContributorInputs& inputs;
		std::size_t contributor;  // resolved index
		MaterialRecord* out;      // null for takesPass and covers

		const void* HeldPointer() const;
		std::uint16_t OwnOffset(std::uint32_t a_local) const;  // OwnTexture's byte offset in the snapshot, or 0
															   // Leaves a_out as it is if the snapshot lacks the bytes.
		void Read(std::size_t a_offset, void* a_out, std::size_t a_bytes) const;
	};
}

namespace SceneRenderer::Extensions
{
	struct MaterialContributorEntry
	{
		std::string name;
		Api::MaterialStage stage = Api::MaterialStage::After;
		std::uint8_t order = 0;
		std::span<const std::uint32_t> registers;
		std::uint32_t firstSlot = 0;
		std::uint32_t witnessWords = 0, firstWord = 0;
		std::uint32_t signatureBits = 0;
		Api::MaterialClass materialClass;
		std::uint8_t classIndex = kNoMaterialClass;
		decltype(Api::MaterialContributor::textures) textures = nullptr;
		decltype(Api::MaterialContributor::sample) sample = nullptr;
		decltype(Api::MaterialContributor::takesPass) takesPass = nullptr;
		decltype(Api::MaterialContributor::covers) covers = nullptr;
		decltype(Api::MaterialContributor::evaluate) evaluate = nullptr;
	};

	struct MaterialContributorTable
	{
		std::array<MaterialContributorEntry, kMaterialContributorSlots> entries{};  // by resolved index: stage, then order, then registration
		std::size_t count = 0;
		// Each slot's register, ascending. kNoFeatureTextureRegister past featureTextures.
		std::array<std::uint32_t, kFeatureTextureSlots> featureTextureRegisters = [] {
			std::array<std::uint32_t, kFeatureTextureSlots> registers{};
			registers.fill(kNoFeatureTextureRegister);
			return registers;
		}();
		std::uint32_t featureTextures = 0;
		std::uint32_t signatureBits = 0;
		std::uint32_t witnessWords = 0;
		bool classes = false;
	};

	void ResolveMaterialContributors(std::span<const MaterialContributorEntry> a_registered);
	const MaterialContributorTable& MaterialContributors();
	inline std::span<const MaterialContributorEntry> MaterialContributorList()
	{
		const auto& table = MaterialContributors();
		return std::span(table.entries).first(table.count);
	}

	// The feature texture slots in use. Later slots are never written.
	inline std::uint32_t FeatureTextureCount() { return MaterialContributors().featureTextures; }
	inline std::uint32_t FeatureTextureRegister(std::uint32_t a_slot)
	{
		return a_slot < kFeatureTextureSlots ? MaterialContributors().featureTextureRegisters[a_slot] : kNoFeatureTextureRegister;
	}
	// The slot for PS texture register a_register, or -1.
	inline int FeatureTextureSlotOf(std::uint32_t a_register)
	{
		const auto& table = MaterialContributors();
		for (std::uint32_t slot = 0; slot < table.featureTextures; ++slot)
			if (table.featureTextureRegisters[slot] == a_register)
				return static_cast<int>(slot);
		return -1;
	}
	// Pass bits the contributors branch on, ORed into the material signature.
	inline std::uint32_t MaterialSignatureBits() { return MaterialContributors().signatureBits; }

	// Material capture. Any thread the material is alive on.
	std::uint8_t MaterialClassOf(const void* a_vtable);
	std::uint32_t MaterialClassBytes(std::uint8_t a_class, const RE::BSShaderMaterial& a_material);
	void MaterialClassTextureFields(std::uint8_t a_class, const RE::BSShaderMaterial& a_material, std::uint16_t* a_out, std::uint32_t& a_count);
	bool MaterialClassVanillaAsBase(std::uint8_t a_class);

	// Game thread, in the game half.
	void SampleMaterialContributors(MaterialContributorSamples& a_out);

	// SetupMaterial's chain, on the scene lane or the join pool:
	//   o = EvaluateReplace(in, out); covered = o == Made || (o == HandBack && vanilla's evaluation);
	//   if (!covered || MaterialRetryable(in)) uncovered; else EvaluateAfter(in, out).
	// The first active Replace contributor that takes the pass evaluates it. HandBack when none does.
	Api::MaterialOutcome EvaluateReplace(const MaterialContributorInputs& a_inputs, MaterialRecord& a_out);
	// Whether an active After contributor is not ready yet, so the material must be evaluated again later.
	bool MaterialRetryable(const MaterialContributorInputs& a_inputs);
	void EvaluateAfter(const MaterialContributorInputs& a_inputs, MaterialRecord& a_out);
}
