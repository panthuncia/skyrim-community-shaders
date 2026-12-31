#pragma once

#include "RenderGraph/ConstantFields.h"

#include <array>
#include <concepts>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <typeinfo>
#include <utility>

/**
* @brief What a pass's `prepare` is given (AnchorPasses.h). A prepare runs on the render owner, in the client's commit, on every run the
* client is active in. A pass whose prepare asks for no work does nothing on that run.
*
* It may read adopted settings, snapshot blocks and what the render side owns. It may not read engine memory, wait or lock. It outlives the
* function that made it, so capture by value, or pointers to what lives as long as the client.
*/
namespace RenderGraph::AnchorPasses
{
	/** @brief For a pass that takes no constants or data. */
	struct NoConstants
	{};

	/** @brief Thread groups. Also made from anything with an x and a y, such as Util::RenderDispatchCount(). */
	struct Groups
	{
		constexpr Groups(std::uint32_t a_x, std::uint32_t a_y = 1, std::uint32_t a_z = 1) :
			x(a_x), y(a_y), z(a_z) {}

		template <class T>
			requires requires(const T& a_count) { { a_count.x } -> std::convertible_to<std::uint32_t>; { a_count.y } -> std::convertible_to<std::uint32_t>; }
		constexpr Groups(const T& a_count) :
			x(a_count.x), y(a_count.y), z(1)
		{}

		std::uint32_t x, y, z;
	};

	namespace Detail
	{
		/** @brief A pass's place in the latch and gate that its builder owns. Opaque outside AnchorPasses.cpp. */
		struct PassState;

		template <class Constants>
		consteval std::uint32_t ConstantsBytes()
		{
			if constexpr (std::same_as<Constants, NoConstants>) {
				return 0;
			} else {
				static_assert(ConstantFields::Packed<Constants>(),
					"HLSL would lay this constants struct out differently. Order or pad its fields so that none crosses a 16-byte row, and use only "
					"float, float2 to float4, float4x4, int, int2, uint, uint2, uint4, arrays of whole rows and structs of whole rows");
				return sizeof(Constants);
			}
		}

		class RunBase
		{
		public:
			explicit RunBase(const PassState& a_state) :
				state(a_state) {}
			RunBase(const RunBase&) = delete;
			RunBase& operator=(const RunBase&) = delete;

			/**
			* @brief a_done runs once this run was submitted, and never when its work is dropped. A change that must not be lost with the work goes
			* here, not in prepare itself.
			*/
			void AfterSubmit(std::function<void()> a_done) const;

		protected:
			void OpenDispatch(const Groups& a_groups, const void* a_constants = nullptr, std::uint32_t a_bytes = 0);
			void OpenDraw(const void* a_constants = nullptr, std::uint32_t a_bytes = 0);
			void OpenOnce(std::shared_ptr<const void> a_data = {});

		private:
			/** @brief The gate entry of the next dispatch, draw or copy. Fatal past those the pass has. */
			std::uint32_t Next(const void* a_constants, std::uint32_t a_bytes);

			const PassState& state;
			std::uint32_t used = 0;
		};
	}

	/** @brief A Dispatch's. Each call is one more dispatch with constants of its own, up to Dispatch::steps. */
	template <class Constants = NoConstants>
	class Run : public Detail::RunBase
	{
	public:
		using RunBase::RunBase;

		void Dispatch(const Constants& a_constants, const Groups& a_groups) { OpenDispatch(a_groups, &a_constants, sizeof(Constants)); }
	};

	template <>
	class Run<NoConstants> : public Detail::RunBase
	{
	public:
		using RunBase::RunBase;

		void Dispatch(const Groups& a_groups) { OpenDispatch(a_groups); }
	};

	/** @brief A Draw's. */
	template <class Constants = NoConstants>
	class DrawRun : public Detail::RunBase
	{
	public:
		using RunBase::RunBase;

		void Draw(const Constants& a_constants) { OpenDraw(&a_constants, sizeof(Constants)); }
	};

	template <>
	class DrawRun<NoConstants> : public Detail::RunBase
	{
	public:
		using RunBase::RunBase;

		void Draw() { OpenDraw(); }
	};

	/** @brief A Copy's. */
	class CopyRun : public Detail::RunBase
	{
	public:
		using RunBase::RunBase;

		void Copy() { OpenOnce(); }
	};

	/** @brief A Clear's. */
	class ClearRun : public Detail::RunBase
	{
	public:
		using RunBase::RunBase;

		void Clear() { OpenOnce(); }
	};

	/** @brief A Custom's. a_data is handed to its record, which may run on another thread, so it holds no pointer to what changes. */
	template <class Data = NoConstants>
	class RecordRun : public Detail::RunBase
	{
	public:
		using RunBase::RunBase;

		void Record(Data a_data) { OpenOnce(std::make_shared<const Data>(std::move(a_data))); }
	};

	template <>
	class RecordRun<NoConstants> : public Detail::RunBase
	{
	public:
		using RunBase::RunBase;

		void Record() { OpenOnce(); }
	};

	namespace Detail
	{
		template <template <class> class RunOf, class F, class T>
		std::type_identity<T> RunTypeOf(void (F::*)(RunOf<T>&) const);
		template <template <class> class RunOf, class F, class T>
		std::type_identity<T> RunTypeOf(void (F::*)(RunOf<T>&));

		/** @brief The T of a function that takes RunOf<T>&. */
		template <template <class> class RunOf, class F>
		using RunType = typename decltype(RunTypeOf<RunOf>(&F::operator()))::type;

		template <class F, template <class> class RunOf>
		concept TakesRun = requires { typename RunType<RunOf, F>; };
	}

	/** @brief A lambda that takes RunOf<Constants>&, or RunOf<>& for a pass without constants. */
	template <template <class> class RunOf>
	class Prepare
	{
	public:
		Prepare() = default;

		template <class F>
			requires Detail::TakesRun<F, RunOf>
		Prepare(F a_function)
		{
			using Constants = Detail::RunType<RunOf, F>;
			bytes = Detail::ConstantsBytes<Constants>();
			if constexpr (!std::same_as<Constants, NoConstants>)
				type = &typeid(Constants);
			call = [function = std::move(a_function)](const Detail::PassState& a_state) mutable {
				RunOf<Constants> run(a_state);
				function(run);
			};
		}

		explicit operator bool() const { return static_cast<bool>(call); }

		std::function<void(const Detail::PassState&)> call;
		const std::type_info* type = nullptr;  // null without constants
		std::uint32_t bytes = 0;
	};

	/** @brief A value Builder::EachRun makes on every run, for the prepares of the same client. Copy it into them. */
	template <class T>
	class PerRun
	{
	public:
		explicit PerRun(std::shared_ptr<const std::optional<T>> a_value) :
			value(std::move(a_value)) {}

		const T& operator*() const { return **value; }
		const T* operator->() const { return &**value; }

	private:
		std::shared_ptr<const std::optional<T>> value;
	};
}
