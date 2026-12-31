#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <tuple>
#include <type_traits>
#include <utility>

/**
 * @brief The C++ side of constant buffers declared from one field list (package/Shaders/Common/ConstantFields.hlsli).
 *
 *     struct MyConstants { MY_CONSTANTS(CONSTANT_FIELD, CONSTANT_FIELD_ARRAY) };
 *     CS_ASSERT_CONSTANT_LAYOUT(MyConstants, MY_CONSTANTS);
 *
 * The assertion compares each field's C++ offset with HLSL's cbuffer packing, so a field that would cross a 16-byte row does not compile.
 *
 * Packed<T>() checks a plain struct without a field list, such as one in an .hlsli that C++ includes too.
 */
namespace ConstantFields
{
	template <class T>
	inline constexpr std::size_t kHlslBytes = 0;
	template <>
	inline constexpr std::size_t kHlslBytes<float> = 4;
	template <>
	inline constexpr std::size_t kHlslBytes<float2> = 8;
	template <>
	inline constexpr std::size_t kHlslBytes<float3> = 12;
	template <>
	inline constexpr std::size_t kHlslBytes<float4> = 16;
	template <>
	inline constexpr std::size_t kHlslBytes<std::uint32_t> = 4;
	template <>
	inline constexpr std::size_t kHlslBytes<std::int32_t> = 4;
	template <>
	inline constexpr std::size_t kHlslBytes<DirectX::XMINT2> = 8;
	template <>
	inline constexpr std::size_t kHlslBytes<DirectX::XMUINT2> = 8;
	template <>
	inline constexpr std::size_t kHlslBytes<DirectX::XMUINT4> = 16;
	template <>
	inline constexpr std::size_t kHlslBytes<float4x4> = 64;

	struct Field
	{
		std::size_t offset;
		std::size_t bytes;  // of one element
		std::size_t count;  // 0: not an array
	};

	template <class T>
	consteval Field Of(std::size_t a_offset, std::size_t a_count)
	{
		static_assert(kHlslBytes<T> != 0 && kHlslBytes<T> == sizeof(T), "a constant field's type has no HLSL counterpart of its size");
		return { a_offset, sizeof(T), a_count };
	}

	/** @brief Whether every field lies where cbuffer packing puts it. */
	consteval bool MatchCbuffer(std::initializer_list<Field> a_fields, std::size_t a_structBytes)
	{
		std::size_t end = 0;
		for (const auto& field : a_fields) {
			// Arrays and matrices start on a row. Any other field moves on when it would cross one.
			const bool rows = field.count != 0 || field.bytes > 16;
			if (rows || end % 16 + field.bytes > 16)
				end = (end + 15) / 16 * 16;
			if (field.offset != end)
				return false;
			// An array's elements each start on a row, so only whole-row elements lie as C++ packs them.
			if (field.count != 0 && field.bytes % 16 != 0)
				return false;
			end += field.bytes * (field.count != 0 ? field.count : 1);
		}
		return (end + 15) / 16 * 16 == a_structBytes;
	}

	namespace Detail
	{
		template <class T>
		struct Elements
		{
			using Type = T;
			static constexpr std::size_t kCount = 0;
		};
		template <class T, std::size_t N>
		struct Elements<T[N]>
		{
			using Type = T;
			static constexpr std::size_t kCount = N;
		};
		template <class T, std::size_t N>
		struct Elements<std::array<T, N>> : Elements<T[N]>
		{};

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++26-extensions"
		/** @brief Never called: it only names the types of a struct's fields. */
		template <class T>
		auto FieldTypes(T& a_value)
		{
			auto& [... fields] = a_value;
			return static_cast<std::tuple<std::type_identity<std::remove_cvref_t<decltype(fields)>>...>*>(nullptr);
		}
#pragma clang diagnostic pop
	}

	template <class T>
	consteval bool Packed();

	namespace Detail
	{
		/** @brief Moves a_end past a field, whose C++ and HLSL offsets must both be a_end. */
		template <class Field>
		consteval bool Place(std::size_t& a_end)
		{
			using Element = typename Elements<Field>::Type;
			constexpr bool nested = kHlslBytes<Element> == 0;
			if constexpr (nested) {
				if constexpr (!std::is_class_v<Element> || !std::is_aggregate_v<Element>)
					return false;
				else if (sizeof(Element) % 16 != 0 || !Packed<Element>())
					return false;
			} else if (sizeof(Element) != kHlslBytes<Element>) {
				return false;
			}
			const bool rows = nested || Elements<Field>::kCount != 0 || sizeof(Element) > 16;
			if (rows && (a_end % 16 != 0 || sizeof(Element) % 16 != 0))
				return false;
			if (a_end % alignof(Field) != 0 || (!rows && a_end % 16 + sizeof(Element) > 16))
				return false;
			a_end += sizeof(Field);
			return true;
		}
	}

	/**
	* @brief Whether a struct's fields lie at the same offsets in C++, in a cbuffer and in a struct loaded from a raw buffer: they follow each
	* other without gaps, and none crosses a 16-byte row.
	*/
	template <class T>
	consteval bool Packed()
	{
		std::size_t end = 0;
		return [&]<class... Field>(std::tuple<std::type_identity<Field>...>*) {
			return (Detail::Place<Field>(end) && ...);
		}(decltype(Detail::FieldTypes(std::declval<T&>())){ nullptr });
	}
}

using RowMatrix = float4x4;
// HLSL's names, for the structs that both languages include.
using int2 = DirectX::XMINT2;
using uint2 = DirectX::XMUINT2;
using uint4 = DirectX::XMUINT4;

#define CONSTANT_FIELD(T, N) T N;
#define CONSTANT_FIELD_ARRAY(T, N, C) std::array<T, C> N;

#define CONSTANT_FIELD_CHECK(T, N) ConstantFields::Of<T>(offsetof(Constants, N), 0),
#define CONSTANT_FIELD_ARRAY_CHECK(T, N, C) ConstantFields::Of<T>(offsetof(Constants, N), C),

#define CS_ASSERT_CONSTANT_LAYOUT(STRUCT, FIELDS)                                                                             \
	static_assert([]() consteval {                                                                                            \
		using Constants = STRUCT;                                                                                             \
		return ConstantFields::MatchCbuffer({ FIELDS(CONSTANT_FIELD_CHECK, CONSTANT_FIELD_ARRAY_CHECK) }, sizeof(Constants)); \
	}(),                                                                                                                      \
		#STRUCT " is not laid out as the cbuffer its field list makes in HLSL")
