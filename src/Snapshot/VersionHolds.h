#pragma once

// Who keeps an old scene version alive. A shared_ptr knows how many holders it has, not which. A member that keeps a version, or an object
// made for one, is a Held with the name of its site. Each version has a record with a count per site, so a report can name the holders of a
// version that should be gone. docs/development/lifetimes.md describes when to use one.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

namespace Snapshot::VersionHolds
{
	inline constexpr std::size_t kSites = 48;
	// A version takes a record that no site holds. A leak keeps its record. With none free, a version is not followed.
	inline constexpr std::size_t kRecords = 256;
	// A version held this many versions after it was replaced counts as left behind: the frames in flight keep far fewer.
	inline constexpr std::uint64_t kLeftBehind = 64;

	/** @brief A version's holders. Any thread counts; one thread begins versions. */
	struct Record
	{
		std::atomic<std::uint64_t> version{ 0 };  // 0 for an unused record
		std::atomic<std::uint64_t> ordinal{ 0 };
		std::atomic<std::int64_t> madeMs{ 0 };
		std::array<std::atomic<std::uint32_t>, kSites> held{};

		std::uint64_t Total() const
		{
			std::uint64_t total = 0;
			for (const auto& count : held)
				total += count.load(std::memory_order_acquire);
			return total;
		}
	};

	/** @brief The records of one kind of version. One per process for the scene's (Get), its own in a test. */
	class Table
	{
	public:
		/** @brief The versions' owner thread, when a_version is published. Null when no record is free or for version 0. */
		Record* Begin(std::uint64_t a_version)
		{
			const auto ordinal = newest.fetch_add(1, std::memory_order_acq_rel) + 1;
			if (!a_version)
				return nullptr;
			for (std::size_t i = 0; i < kRecords; ++i) {
				auto& record = records[next++ % kRecords];
				if (record.Total())
					continue;
				record.version.store(a_version, std::memory_order_relaxed);
				record.madeMs.store(NowMs(), std::memory_order_relaxed);
				record.ordinal.store(ordinal, std::memory_order_release);
				return &record;
			}
			return nullptr;
		}

		/** @brief Any thread: how many held versions are left behind, and the oldest one's record (null when there is none). */
		std::pair<std::size_t, const Record*> LeftBehind() const
		{
			std::size_t count = 0;
			const Record* oldest = nullptr;
			const auto now = newest.load(std::memory_order_acquire);
			for (const auto& record : records) {
				const auto ordinal = record.ordinal.load(std::memory_order_acquire);
				if (!ordinal || now - ordinal < kLeftBehind || !record.Total())
					continue;
				++count;
				if (!oldest || ordinal < oldest->ordinal.load(std::memory_order_relaxed))
					oldest = &record;
			}
			return { count, oldest };
		}

		static std::int64_t NowMs()
		{
			return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

	private:
		std::array<Record, kRecords> records{};
		std::atomic<std::uint64_t> newest{ 0 };
		std::size_t next = 0;  // the owner thread's
	};

	/** @brief The scene publications' table. Never destroyed, since holders may outlive static destruction. */
	inline Table& Get()
	{
		static auto& table = *new Table();
		return table;
	}

	namespace Detail
	{
		inline constinit std::array<std::atomic<const char*>, kSites> names{};
		inline constinit std::atomic<std::size_t> used{ 0 };
	}

	/** @brief Start-up: a site's index. Sites past the table share the last one. */
	inline std::size_t AddSite(const char* a_name)
	{
		const auto index = Detail::used.fetch_add(1, std::memory_order_relaxed);
		if (index >= kSites - 1) {
			Detail::names[kSites - 1].store("a site past the table", std::memory_order_release);
			return kSites - 1;
		}
		Detail::names[index].store(a_name, std::memory_order_release);
		return index;
	}

	/** @brief Any thread: "scene publication x2, visibility readback region x1", or "no named holder". */
	inline std::string Describe(const Record& a_record)
	{
		std::string text;
		for (std::size_t i = 0; i < kSites; ++i) {
			const auto count = a_record.held[i].load(std::memory_order_acquire);
			const auto* name = Detail::names[i].load(std::memory_order_acquire);
			if (!count || !name)
				continue;
			text += (text.empty() ? "" : ", ") + std::string(name) + " x" + std::to_string(count);
		}
		return text.empty() ? "no named holder" : text;
	}

	/** @brief Any thread: the oldest version left behind, its age and its holders, or empty when there is none. */
	inline std::string DescribeOldest(const Table& a_table = Get())
	{
		const auto [count, oldest] = a_table.LeftBehind();
		if (!oldest)
			return {};
		return "version " + std::to_string(oldest->version.load(std::memory_order_relaxed)) + ", made " +
		       std::to_string((std::max<std::int64_t>)(Table::NowMs() - oldest->madeMs.load(std::memory_order_relaxed), 0) / 1000) + " s ago, held by: " + Describe(*oldest);
	}

	/** @brief A site's name as a template argument. */
	template <std::size_t N>
	struct SiteName
	{
		char text[N]{};
		consteval SiteName(const char (&a_text)[N]) { std::copy_n(a_text, N, text); }
	};

	/**
	 * @brief A shared_ptr<const T> that counts itself in its version's record under the name of its site. HoldsOf(const T&), found beside T,
	 * gives the record, null for an object of no version. It reads like the shared_ptr, and copies of the inner pointer are not counted.
	 */
	template <class T, SiteName Site>
	class Held
	{
	public:
		using Pointer = std::shared_ptr<const T>;

		Held() = default;
		Held(std::nullptr_t) {}
		template <class U>
			requires std::is_convertible_v<std::shared_ptr<U>, Pointer> && (!std::is_void_v<T>)
		Held(std::shared_ptr<U> a_pointer) :
			pointer(std::move(a_pointer)), record(pointer ? HoldsOf(*pointer) : nullptr)
		{
			Count(1);
		}
		/** @brief Another site's hold. As Held<void, ...> it may be of any type, which keeps the version's record. */
		template <class U, SiteName Other>
			requires std::is_convertible_v<std::shared_ptr<const U>, Pointer>
		Held(const Held<U, Other>& a_other) :
			pointer(a_other.pointer), record(a_other.record)
		{
			Count(1);
		}
		Held(const Held& a_other) :
			pointer(a_other.pointer), record(a_other.record)
		{
			Count(1);
		}
		Held(Held&& a_other) noexcept :
			pointer(std::move(a_other.pointer)), record(std::exchange(a_other.record, nullptr))
		{}
		Held& operator=(Held a_other) noexcept
		{
			std::swap(pointer, a_other.pointer);
			std::swap(record, a_other.record);
			return *this;
		}
		~Held() { Count(-1); }

		void reset() { *this = Held(); }
		/** @brief The pointer, no longer counted here. */
		Pointer Take()
		{
			Count(-1);
			record = nullptr;
			return std::move(pointer);
		}
		const Pointer& Shared() const { return pointer; }
		operator const Pointer&() const { return pointer; }
		template <class U>
			requires(!std::is_same_v<std::shared_ptr<U>, Pointer> && std::is_convertible_v<Pointer, std::shared_ptr<U>>)
		operator std::shared_ptr<U>() const
		{
			return pointer;
		}
		const T* get() const { return pointer.get(); }
		std::add_lvalue_reference_t<const T> operator*() const { return *pointer; }
		const T* operator->() const { return pointer.get(); }
		explicit operator bool() const { return pointer != nullptr; }
		friend bool operator==(const Held& a_held, std::nullptr_t) { return !a_held.pointer; }
		template <class U>
		friend bool operator==(const Held& a_held, const std::shared_ptr<U>& a_other)
		{
			return a_held.pointer == a_other;
		}
		template <class U, SiteName Other>
		bool operator==(const Held<U, Other>& a_other) const
		{
			return pointer == a_other.Shared();
		}

	private:
		template <class, SiteName>
		friend class Held;

		void Count(int a_by)
		{
			if (!record)
				return;
			static const std::size_t site = AddSite(Site.text);
			record->held[site].fetch_add(static_cast<std::uint32_t>(a_by), std::memory_order_acq_rel);
		}

		Pointer pointer;
		Record* record = nullptr;
	};
}
