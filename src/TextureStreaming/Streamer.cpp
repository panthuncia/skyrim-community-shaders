#include "Streamer.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/Holders.h"

#include "Features/TextureStreaming.h"
#include "Globals.h"
#include "Policy.h"
#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Native/Native.h"
#include "TextureStreaming/GraphWindows.h"
#include "TextureStreaming/Report.h"
#include "TextureStreaming/UpgradeQueue.h"
#include "Utils/FileSystem.h"
#include "Utils/Logging.h"
#include "Utils/Switches.h"
#include "Vram/GraphMemory.h"
#include "Vram/Target.h"

#include <DirectXTex.h>
#include <Resources/Mover.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace TextureStreaming
{
	namespace
	{
		// The DDS file's header: the magic, DDS_HEADER, and DDS_HEADER_DXT10 when its four-cc says so.
		constexpr std::uint32_t kDdsMagic = 0x20534444;
		constexpr std::uint32_t kDx10FourCC = 0x30315844;
		constexpr std::uint32_t kHeaderBytes = 0x80, kDx10HeaderBytes = 0x94;
		constexpr std::uint32_t kMaxDimension = 0x4000;
		constexpr std::chrono::milliseconds kTick{ 250 };
		// Upgrades the streaming workers have at a time, at most. They take window builds in order, so a base window, which an object waits
		// for before it is drawn, would queue behind every upgrade posted before it: hundreds after a load. The next one is posted as one is
		// built (UpgradeQueue). One still pending after kInFlightTicks stops counting, so a lost build cannot stall the rest.
		constexpr std::uint32_t kMaxUpgradesInFlight = 8;
		constexpr std::uint32_t kInFlightTicks = 8;
		// The same for windows that give memory back. A change of worldspace wants hundreds at once, and the new place's base windows would
		// queue behind them. They are short jobs: this many hold a base window up for well under a tick.
		constexpr std::uint32_t kMaxDowngradesInFlight = 32;
		// A window asked for and not there after this many ticks with frames is asked for again: its job failed, or a later one replaced it.
		constexpr std::uint32_t kAskAgainTicks = 40;
		// The same for a base window whose load failed, which its objects are drawn without: about a second.
		constexpr std::uint32_t kBaseAskAgainTicks = 4;
		// While the last window could not be made for want of memory or descriptor slots, a tick asks for this many failed base windows and
		// upgrades only: each try reads its file. The first window that is made shows that there is room again.
		constexpr std::size_t kBaseTriesWithoutRoom = 8;
		constexpr std::size_t kUpgradesWithoutRoom = 1;
		// The driver's use at this share of its budget may be clamped to it.
		constexpr double kClampedShare = 0.995;
		constexpr std::uint64_t kWindowSlackShare = 8;  // a part in this many of the windows' bytes: see MeasureAllowance
		constexpr std::size_t kMaxReleasesPerTick = 16;
		// After a change of worldspace, for this long (about 8 s, through most loads), what is not wanted goes at once: the last place's demand is over.
		constexpr std::uint32_t kWorldChangeTicks = 32;

		std::uint32_t SwitchNumber(std::string_view a_name, std::uint32_t a_default)
		{
			const auto text = ::Switches::Value(a_name);
			std::uint32_t value = a_default;
			if (!text.empty())
				std::from_chars(text.data(), text.data() + text.size(), value);
			return value;
		}

		// The menu's values, with the switches that are set in their place.
		Settings WithSwitches(Settings a_settings)
		{
			const auto flag = [](std::string_view a_name, bool a_value) {
				const auto text = ::Switches::Value(a_name);
				return text.empty() ? a_value : text != "0";
			};
			a_settings.distance = flag("CS_DCLF_TEX_DISTANCE", a_settings.distance);
			a_settings.feedback = flag("CS_DCLF_TEX_FEEDBACK", a_settings.feedback);
			if (const auto text = ::Switches::Value("CS_DCLF_TEX_STREAM_DISTANCE_SCALE"); !text.empty())
				std::from_chars(text.data(), text.data() + text.size(), a_settings.distanceScale);
			a_settings.baseSize = SwitchNumber("CS_DCLF_TEX_STREAM_BASE", a_settings.baseSize);
			a_settings.rateMB = SwitchNumber("CS_DCLF_TEX_STREAM_RATE_MB", a_settings.rateMB);
			a_settings.budgetMB = SwitchNumber("CS_DCLF_TEX_STREAM_BUDGET_MB", a_settings.budgetMB);
			if (const auto text = ::Switches::Value("CS_DCLF_TEX_STREAM_VISIBLE_OFFSET"); !text.empty())
				std::from_chars(text.data(), text.data() + text.size(), a_settings.visibleOffset);
			a_settings.visibleOffset = std::clamp(a_settings.visibleOffset, 0.0f, Policy::kMaxVisibleOffset);
			return a_settings;
		}

		std::mutex g_settingsMutex;
		Settings& CurrentSettings()
		{
			static Settings settings = WithSwitches({});
			return settings;
		}

		// The base window's largest side. Above Policy::kAbsentSide.
		std::uint32_t BaseSize()
		{
			static const std::uint32_t size = std::clamp(GetSettings().baseSize, 64u, 1024u);
			return size;
		}

		/** @brief How a texture's last window build ended, for reports. */
		enum class BuildStep : std::uint8_t
		{
			None,
			Skipped,
			Failed,
			Queued,
			ShellGone,
			WouldCoarsen,
			Shown
		};

		struct Texture
		{
			TextureId id = 0;
			std::string path;
			winrt::com_ptr<ID3D11Device> device;
			D3D11_TEXTURE2D_DESC desc{};
			std::uint32_t headerBytes = 0;
			std::uint32_t baseTop = 0;
			std::uint64_t fullBytes = 0;
			std::vector<std::uint64_t> bytesFrom;  // by top: the window's bytes

			// Keeps the view from finishing its destruction under a call that names it: the gone callback takes it first.
			std::mutex stateMutex;
			ID3D11ShaderResourceView* shell = nullptr;  // not held: the record goes when the view does
			std::uint64_t residentBytes = 0;
			std::string failure;  // why the last failed load failed
			BuildStep lastStep = BuildStep::None;
			std::uint32_t lastTop = 0;  // the mip that build asked for
			std::chrono::steady_clock::time_point lastStepAt;
			std::shared_ptr<GraphWindows::Window> graphWindow;  // the shell's current window, when the render graph owns it

			std::mutex buildMutex;  // one build of a texture at a time
			std::atomic<std::uint32_t> residentTop{ Policy::kNoWindow };
			std::atomic<bool> baseReady{ false };  // a window exists, or a load failed
			Policy::FailedLoads failures;
			bool GaveUp() const { return failures.GaveUp(); }
			std::atomic<bool> baseRequested{ false };
			std::atomic<const char*> pinnedBy{ "" };  // set before pinned
			std::atomic<bool> pinned{ false };        // set under stateMutex, so an install sees it or has ended before
			// When PinFull last asked for the full window (steady clock, ms): it asks again while the window is not there (a later revision
			// of the controller's may have replaced the request).
			std::atomic<std::int64_t> pinAskedMs{ 0 };
			std::atomic<std::uint64_t> nextRevision{ kBaseRevision + 1 };

			std::atomic<bool> texelRequested{ false };
			std::atomic<TexelState> texelState{ TexelState::Pending };
			std::array<float, 4> texel{};  // written before texelState leaves Pending

			// The tick's alone.
			Policy::Pace pace;
			std::uint32_t pendingTop = Policy::kNoWindow;  // asked for, not there yet
			std::uint32_t pendingTicks = 0;
			std::uint32_t brokenTicks = 0;                                     // since the last try of a file that counts as broken
			float distanceFootprint = std::numeric_limits<float>::infinity();  // this tick's demand: the finest noted of each kind
			float visibleFootprint = std::numeric_limits<float>::infinity();
			std::uint32_t wantedTop = 0;
		};

		std::shared_mutex g_mutex;
		std::unordered_map<TextureId, std::shared_ptr<Texture>> g_textures;
		std::unordered_map<const void*, std::shared_ptr<Texture>> g_shells;
		std::atomic<TextureId> g_nextId{ 1 };

		std::shared_mutex g_hooksMutex;
		Scheduler g_scheduler;
		std::function<void(const ID3D11ShaderResourceView*)> g_windowListener;
		std::function<void(DemandSink&)> g_demandSource;

		std::mutex g_retiredMutex;
		std::vector<TextureId> g_retired;
		[[maybe_unused]] const bool g_streamerHolders = ::Snapshot::Holders::Register({ .name = "TextureStreaming.Textures", .bound = ::Snapshot::Holders::Bound::Record, .side = ::Snapshot::Holders::Side::Any, .count = [] {
																						   std::shared_lock lock(g_mutex);
																						   return ::Snapshot::Holders::Count{ .items = g_textures.size() + g_shells.size() };
																					   },
			.holds = "a streamed texture or its engine shell, let go by the shell's release callback" });
		[[maybe_unused]] const bool g_streamerRetiredHolders = ::Snapshot::Holders::Register({ .name = "TextureStreaming.Retired", .bound = ::Snapshot::Holders::Bound::Frame, .side = ::Snapshot::Holders::Side::Any, .count = [] {
																								  std::scoped_lock lock(g_retiredMutex);
																								  return ::Snapshot::Holders::Count{ .items = g_retired.size() };
																							  },
			.holds = "a released texture id waiting for the streaming worker's tick" });
		std::mutex g_directMutex;
		std::vector<std::pair<TextureId, std::uint32_t>> g_direct;  // builds with no scheduler: the tick runs them

		UpgradeQueue g_upgradeQueue{ kMaxUpgradesInFlight };

		std::mutex g_texelMutex;
		std::vector<TextureId> g_texelRequests;  // FileTexel's, for the tick

		std::atomic<int> g_forceTop{ -1 };
		std::atomic<bool> g_ticking{ false };
		std::atomic<bool> g_noRoom{ false };  // the last window build that read its file could not make the window

		std::atomic<std::uint64_t> g_cardBytes{ 0 }, g_driverBudgetBytes{ 0 }, g_budgetBytes{ 0 }, g_targetBytes{ 0 }, g_usedBytes{ 0 }, g_overflowBytes{ 0 }, g_otherBytes{ 0 }, g_outsideBytes{ 0 }, g_allowanceBytes{ 0 }, g_visibleBytes{ 0 };
		std::atomic<float> g_distancePullback{ 0.0f }, g_visiblePullback{ 0.0f };
		std::atomic<std::uint64_t> g_behind{ 0 };
		std::atomic<std::uint64_t> g_worldChanges{ 0 };
		std::mutex g_dumpMutex;
		struct Dump
		{
			std::filesystem::path path;
			std::function<void(std::size_t)> done;
			const char* report = nullptr;  // what the report is written for, or none is
		};
		std::vector<Dump> g_dumps;
		std::atomic<std::uint64_t> g_residentBytes{ 0 }, g_fullBytes{ 0 }, g_wantedBytes{ 0 }, g_windowsBuilt{ 0 }, g_bytesRead{ 0 }, g_loadFailures{ 0 },
			g_passedThrough{ 0 }, g_engineFailures{ 0 }, g_upgrades{ 0 }, g_downgrades{ 0 }, g_pressureDowngrades{ 0 }, g_noted{ 0 }, g_withWindow{ 0 }, g_feedbackReported{ 0 }, g_feedbackFiner{ 0 },
			g_baseBuilds{ 0 }, g_baseReadMicros{ 0 }, g_baseCreateMicros{ 0 }, g_otherBuilds{ 0 }, g_otherReadMicros{ 0 }, g_otherCreateMicros{ 0 };

		std::shared_ptr<Texture> Find(TextureId a_id)
		{
			std::shared_lock lock(g_mutex);
			const auto it = g_textures.find(a_id);
			return it == g_textures.end() ? nullptr : it->second;
		}

		std::shared_ptr<Texture> FindShell(const void* a_view)
		{
			std::shared_lock lock(g_mutex);
			const auto it = g_shells.find(a_view);
			return it == g_shells.end() ? nullptr : it->second;
		}

		std::uint32_t MipSide(std::uint32_t a_side, std::uint32_t a_mip) { return std::max(a_side >> a_mip, 1u); }

		std::uint64_t MipBytes(const D3D11_TEXTURE2D_DESC& a_desc, std::uint32_t a_mip, std::size_t* a_rowPitch = nullptr)
		{
			std::size_t row = 0, slice = 0;
			if (FAILED(DirectX::ComputePitch(a_desc.Format, MipSide(a_desc.Width, a_mip), MipSide(a_desc.Height, a_mip), row, slice)))
				return 0;
			if (a_rowPitch)
				*a_rowPitch = row;
			return slice;
		}

		std::uint64_t BytesFrom(const D3D11_TEXTURE2D_DESC& a_desc, std::uint32_t a_top)
		{
			std::uint64_t bytes = 0;
			for (std::uint32_t mip = a_top; mip < a_desc.MipLevels; ++mip)
				bytes += MipBytes(a_desc, mip);
			return bytes;
		}

		std::uint32_t LimitTop(const Texture& a_texture, std::uint32_t a_top)
		{
			std::uint32_t top = std::min(a_top == kBaseTop ? a_texture.baseTop : a_top, a_texture.baseTop);
			while (top > 0 && !Policy::TopAllowed(a_texture.desc.Width, a_texture.desc.Height, top))
				--top;
			return top;
		}

		// The file's bytes from a_offset, a_bytes of them. Loose files and plain archive entries seek; a compressed entry's stream reads through.
		bool ReadFile(const std::string& a_path, std::uint64_t a_offset, std::uint64_t a_bytes, std::vector<std::byte>& a_out)
		{
			RE::BSResourceNiBinaryStream stream(a_path.c_str());
			if (!stream.good())
				return false;
			if (a_offset) {
				stream.seek(static_cast<std::int32_t>(a_offset));
				if (stream.tell() != a_offset)
					return false;
			}
			a_out.resize(a_bytes);
			if (!stream.read(reinterpret_cast<char*>(a_out.data()), static_cast<std::uint32_t>(a_bytes)))
				return false;
			g_bytesRead.fetch_add(a_bytes, std::memory_order_relaxed);
			return true;
		}

		// Subresources of mips [a_top, last], which lie in a_bytes one after the other.
		std::vector<D3D11_SUBRESOURCE_DATA> Subresources(const D3D11_TEXTURE2D_DESC& a_desc, std::uint32_t a_top, const std::vector<std::byte>& a_bytes)
		{
			std::vector<D3D11_SUBRESOURCE_DATA> data;
			std::uint64_t offset = 0;
			for (std::uint32_t mip = a_top; mip < a_desc.MipLevels; ++mip) {
				std::size_t row = 0;
				const auto slice = MipBytes(a_desc, mip, &row);
				data.push_back({ a_bytes.data() + offset, static_cast<UINT>(row), static_cast<UINT>(slice) });
				offset += slice;
			}
			return data;
		}

		std::uint64_t WindowOffset(const Texture& a_texture, std::uint32_t a_top)
		{
			std::uint64_t offset = a_texture.headerBytes;
			for (std::uint32_t mip = 0; mip < a_top; ++mip)
				offset += MipBytes(a_texture.desc, mip);
			return offset;
		}

		// Decodes the block that holds the first texel of mip 0's last row.
		bool ReadFileTexel(const Texture& a_texture, std::array<float, 4>& a_out)
		{
			const auto& desc = a_texture.desc;
			std::size_t row = 0, blockRow = 0, blockSlice = 0;
			MipBytes(desc, 0, &row);
			if (FAILED(DirectX::ComputePitch(desc.Format, 4, 4, blockRow, blockSlice)))
				return false;
			const std::uint32_t lastRow = desc.Height - 1;
			std::vector<std::byte> block;
			if (!ReadFile(a_texture.path, a_texture.headerBytes + std::uint64_t(lastRow / 4) * row, blockSlice, block))
				return false;
			const DirectX::Image compressed{ 4, 4, desc.Format, blockRow, blockSlice, reinterpret_cast<std::uint8_t*>(block.data()) };
			DirectX::ScratchImage decoded;
			if (FAILED(DirectX::Decompress(compressed, DXGI_FORMAT_R32G32B32A32_FLOAT, decoded)))
				return false;
			const auto* image = decoded.GetImage(0, 0, 0);
			if (!image)
				return false;
			std::memcpy(a_out.data(), image->pixels + (lastRow % 4) * image->rowPitch, sizeof(a_out));
			return true;
		}

		void ReadRequestedTexels()
		{
			std::vector<TextureId> requests;
			{
				std::scoped_lock lock(g_texelMutex);
				requests.swap(g_texelRequests);
			}
			for (const auto id : requests) {
				const auto texture = Find(id);
				if (!texture)
					continue;
				const bool read = ReadFileTexel(*texture, texture->texel);
				if (!read)
					logger::warn("[TextureStreaming] {}: could not read its last row", texture->path);
				texture->texelState.store(read ? TexelState::Ready : TexelState::NotStreamed, std::memory_order_release);
			}
		}

		/** @brief Records a build's end for DescribeState. Call under the texture's stateMutex. */
		void NoteStep(Texture& a_texture, BuildStep a_step, std::uint32_t a_top)
		{
			a_texture.lastStep = a_step;
			a_texture.lastTop = a_top;
			a_texture.lastStepAt = std::chrono::steady_clock::now();
		}

		void Fail(Texture& a_texture, std::uint32_t a_top, Policy::LoadFailure a_failure, std::string a_why)
		{
			g_loadFailures.fetch_add(1, std::memory_order_relaxed);
			const bool hadGivenUp = a_texture.GaveUp();
			const auto failures = a_texture.failures.Add(a_failure);
			if (a_failure == Policy::LoadFailure::Window) {
				// Without room every load fails, for the same reason.
				if (!g_noRoom.exchange(true, std::memory_order_relaxed) && failures == 1)
					logger::warn("[TextureStreaming] {}: {}; it is tried again, and so are others, which are not logged until a window can be made", a_texture.path, a_why);
			} else if (a_texture.GaveUp()) {
				if (!hadGivenUp)
					logger::warn("[TextureStreaming] {}: {}; {} failures in a row; it is tried again now and then", a_texture.path, a_why, failures);
			} else if (failures == 1) {
				logger::warn("[TextureStreaming] {}: {}; it is tried again", a_texture.path, a_why);
			}
			{
				std::scoped_lock state(a_texture.stateMutex);
				a_texture.failure = std::move(a_why);
				NoteStep(a_texture, BuildStep::Failed, a_top);
			}
			// A base window that failed opens the gate: its objects read zero rather than wait. The tick asks for it again.
			a_texture.baseReady.store(true, std::memory_order_release);
		}

		/** @brief A window's mips, read from the file: its description, its bytes and each mip's place in them. */
		struct WindowRead
		{
			std::uint32_t resident = Policy::kNoWindow;  // the window there when the build started
			std::uint32_t top = 0;
			std::uint64_t bytes = 0;
			D3D11_TEXTURE2D_DESC desc{};
			std::vector<std::byte> contents;
			std::vector<D3D11_SUBRESOURCE_DATA> data;
			std::chrono::steady_clock::time_point started, readDone;
		};

		enum class ReadResult : std::uint8_t
		{
			Ready,
			Skip,   // the window asked for is there, or it would coarsen a pinned texture or, as a late base request, any
			Failed  // counted and logged
		};

		// The build's first half: what to build, and its bytes from the file. The caller holds the texture's build lock.
		ReadResult ReadWindow(Texture& a_texture, std::uint32_t a_top, WindowRead& a_read)
		{
			const auto skip = [&](std::uint32_t a_asked) {
				std::scoped_lock state(a_texture.stateMutex);
				NoteStep(a_texture, BuildStep::Skipped, a_asked);
				return ReadResult::Skip;
			};
			a_read.resident = a_texture.residentTop.load(std::memory_order_relaxed);
			// A late base request does not coarsen what is there.
			if (a_top == kBaseTop && a_read.resident != Policy::kNoWindow)
				return skip(a_texture.baseTop);
			a_read.top = LimitTop(a_texture, a_top);
			// The window asked for is there.
			if (a_read.resident == a_read.top || !Policy::Shows(a_texture.pinned.load(std::memory_order_acquire), a_read.resident, a_read.top))
				return skip(a_read.top);
			a_read.bytes = BytesFrom(a_texture.desc, a_read.top);
			a_read.started = std::chrono::steady_clock::now();
			if (!ReadFile(a_texture.path, WindowOffset(a_texture, a_read.top), a_read.bytes, a_read.contents)) {
				Fail(a_texture, a_read.top, Policy::LoadFailure::File, std::format("could not read {} bytes at offset {} of the file (missing, shorter than its header says, or unreadable)", a_read.bytes, WindowOffset(a_texture, a_read.top)));
				return ReadResult::Failed;
			}
			a_read.readDone = std::chrono::steady_clock::now();
			a_read.desc = a_texture.desc;
			a_read.desc.Width = MipSide(a_read.desc.Width, a_read.top);
			a_read.desc.Height = MipSide(a_read.desc.Height, a_read.top);
			a_read.desc.MipLevels = a_read.desc.MipLevels - a_read.top;
			a_read.data = Subresources(a_texture.desc, a_read.top, a_read.contents);
			return ReadResult::Ready;
		}

		// A window was made.
		void CountBuild(const WindowRead& a_read)
		{
			g_noRoom.store(false, std::memory_order_relaxed);
			const auto micros = [](auto a_span) { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(a_span).count()); };
			const bool base = a_read.resident == Policy::kNoWindow;
			(base ? g_baseBuilds : g_otherBuilds).fetch_add(1, std::memory_order_relaxed);
			(base ? g_baseReadMicros : g_otherReadMicros).fetch_add(micros(a_read.readDone - a_read.started), std::memory_order_relaxed);
			(base ? g_baseCreateMicros : g_otherCreateMicros).fetch_add(micros(std::chrono::steady_clock::now() - a_read.readDone), std::memory_order_relaxed);
		}

		/**
		 * @brief Shows a new window: the shell's binds read a_view from here on, and the listener hears of the swap. a_owner keeps a graph
		 * window's memory (GraphWindows::Window); a D3D11 window needs none, since the shell's reference to its view holds it.
		 */
		void Install(Texture& a_texture, std::uint32_t a_top, std::uint64_t a_bytes, ID3D11ShaderResourceView* a_view, std::shared_ptr<GraphWindows::Window> a_owner)
		{
			const ID3D11ShaderResourceView* shell = nullptr;
			std::uint32_t resident = Policy::kNoWindow;
			bool hadFailed = false;
			std::shared_ptr<GraphWindows::Window> replaced;  // let go outside the texture's lock
			{
				std::scoped_lock state(a_texture.stateMutex);
				if (!a_texture.shell || !Policy::Shows(a_texture.pinned.load(std::memory_order_relaxed), a_texture.residentTop.load(std::memory_order_relaxed), a_top)) {
					NoteStep(a_texture, a_texture.shell ? BuildStep::WouldCoarsen : BuildStep::ShellGone, a_top);
					return;
				}
				shell = a_texture.shell;
				RenderGraph::Engine::Native::StreamSetWindow(a_texture.shell, a_view);
				g_residentBytes.fetch_add(a_bytes, std::memory_order_relaxed);
				g_residentBytes.fetch_sub(a_texture.residentBytes, std::memory_order_relaxed);
				a_texture.residentBytes = a_bytes;
				// A replaced graph window goes once its imports let go of it too, and then after D3D11's last use of it.
				replaced = std::exchange(a_texture.graphWindow, std::move(a_owner));
				if (replaced)
					GraphWindows::NoteHidden(*replaced);
				resident = a_texture.residentTop.exchange(a_top, std::memory_order_acq_rel);
				hadFailed = a_texture.failures.End();
				NoteStep(a_texture, BuildStep::Shown, a_top);
			}
			if (resident == Policy::kNoWindow)
				g_withWindow.fetch_add(1, std::memory_order_relaxed);
			g_windowsBuilt.fetch_add(1, std::memory_order_relaxed);
			a_texture.baseReady.store(true, std::memory_order_release);

			std::function<void(const ID3D11ShaderResourceView*)> listener;
			{
				std::shared_lock lock(g_hooksMutex);
				listener = g_windowListener;
			}
			// Nobody holds a texture's first window yet, but after a failure somebody may hold the answer that there is none.
			if (listener && (resident != Policy::kNoWindow || hadFailed))
				listener(shell);
		}

		/**
		 * @brief Shows a_to, the relocation mover's copy of a_from, if the shell still shows a_from: the same top and bytes in new memory.
		 * The listener hears of it as of any new window. Render thread (the frame boundary's relocation commit).
		 */
		bool ReplaceGraphWindow(Texture& a_texture, const std::shared_ptr<GraphWindows::Window>& a_from, const std::shared_ptr<GraphWindows::Window>& a_to)
		{
			const ID3D11ShaderResourceView* shell = nullptr;
			std::shared_ptr<GraphWindows::Window> replaced;  // let go outside the texture's lock
			{
				std::scoped_lock state(a_texture.stateMutex);
				if (!a_texture.shell || !a_to || a_texture.graphWindow != a_from)
					return false;
				shell = a_texture.shell;
				RenderGraph::Engine::Native::StreamSetWindow(a_texture.shell, GraphWindows::ViewOf(*a_to));
				replaced = std::exchange(a_texture.graphWindow, a_to);
				if (replaced)
					GraphWindows::NoteHidden(*replaced);
			}
			std::function<void(const ID3D11ShaderResourceView*)> listener;
			{
				std::shared_lock lock(g_hooksMutex);
				listener = g_windowListener;
			}
			if (listener)
				listener(shell);
			return true;
		}

		// The build's second half on D3D11: the window made with its mips as initial data, the call the engine's loader makes.
		void CreateOnD3D11(Texture& a_texture, const WindowRead& a_read)
		{
			winrt::com_ptr<ID3D11Texture2D> window;
			winrt::com_ptr<ID3D11ShaderResourceView> view;
			HRESULT result = a_texture.device->CreateTexture2D(&a_read.desc, a_read.data.data(), window.put());
			if (SUCCEEDED(result))
				result = a_texture.device->CreateShaderResourceView(window.get(), nullptr, view.put());
			if (FAILED(result))
				return Fail(a_texture, a_read.top, Policy::LoadFailure::Window, std::format("could not create a {}x{} {} texture with {} mips (error {:#010x})", a_read.desc.Width, a_read.desc.Height, Util::FormatName(a_read.desc.Format), a_read.desc.MipLevels, static_cast<std::uint32_t>(result)));
			Util::SetResourceNameIfUnnamed(window.get(), a_texture.path);
			Util::SetResourceName(view.get(), "TextureStreaming::Window %s SRV", a_texture.path.c_str());
			CountBuild(a_read);
			Install(a_texture, a_read.top, a_read.bytes, view.get(), nullptr);
		}

		/**
		 * @brief Runs a_build, a window build of a_texture. What it throws (a full descriptor heap, no memory for the upload) is a failed load
		 * like any other: whoever waits for the base window goes on, and the tick asks for it again.
		 */
		template <class Step>
		void FailOnThrow(Texture& a_texture, const WindowRead& a_read, Step&& a_build)
		{
			try {
				a_build();
			} catch (const std::exception& e) {
				Fail(a_texture, a_read.top, Policy::LoadFailure::Window, std::format("making its window failed: {}", e.what()));
			} catch (...) {
				Fail(a_texture, a_read.top, Policy::LoadFailure::Window, "making its window failed, with an exception that has no message");
			}
		}

		void Build(Texture& a_texture, std::uint32_t a_top)
		{
			std::scoped_lock build(a_texture.buildMutex);
			WindowRead read;
			FailOnThrow(a_texture, read, [&] {
				if (ReadWindow(a_texture, a_top, read) == ReadResult::Ready)
					CreateOnD3D11(a_texture, read);
			});
		}

		/**
		 * @brief A scheduled build. With graph windows the mips are staged here, and the window is made and installed on the render thread
		 * (GraphWindows::Queue). The caller holds the texture's build lock.
		 */
		std::shared_ptr<PendingWindow> QueueWindow(const std::shared_ptr<Texture>& a_texture, const WindowRead& a_read)
		{
			GraphWindows::Upload upload;
			upload.desc = a_read.desc;
			upload.path = a_texture->path;
			upload.mips = a_read.data;
			upload.install = [texture = std::weak_ptr<Texture>(a_texture), top = a_read.top, bytes = a_read.bytes](const std::shared_ptr<GraphWindows::Window>& a_window) {
				if (const auto locked = texture.lock(); locked && a_window)
					Install(*locked, top, bytes, GraphWindows::ViewOf(*a_window), a_window);
			};
			upload.shell.shows = [texture = std::weak_ptr<Texture>(a_texture)](const GraphWindows::Window& a_window) {
				const auto locked = texture.lock();
				if (!locked)
					return false;
				std::scoped_lock state(locked->stateMutex);
				return locked->shell && locked->graphWindow.get() == &a_window;
			};
			upload.shell.replace = [texture = std::weak_ptr<Texture>(a_texture)](const std::shared_ptr<GraphWindows::Window>& a_from, const std::shared_ptr<GraphWindows::Window>& a_to) {
				const auto locked = texture.lock();
				return locked && ReplaceGraphWindow(*locked, a_from, a_to);
			};
			{
				// Before the queue has it, so that its install's own note comes after.
				std::scoped_lock state(a_texture->stateMutex);
				NoteStep(*a_texture, BuildStep::Queued, a_read.top);
			}
			std::string why;
			auto pending = GraphWindows::Queue(std::move(upload), why);
			if (pending)
				CountBuild(a_read);
			else if (!why.empty())
				Fail(*a_texture, a_read.top, Policy::LoadFailure::Window, std::move(why));
			return pending;
		}

		/** @brief Before the graph is up the window is built through the device at once. */
		std::shared_ptr<PendingWindow> BuildAsync(const std::shared_ptr<Texture>& a_texture, std::uint32_t a_top)
		{
			if (!GraphWindows::Available()) {
				Build(*a_texture, a_top);
				return nullptr;
			}
			std::scoped_lock build(a_texture->buildMutex);
			WindowRead read;
			std::shared_ptr<PendingWindow> pending;
			FailOnThrow(*a_texture, read, [&] {
				if (ReadWindow(*a_texture, a_top, read) == ReadResult::Ready)
					pending = QueueWindow(a_texture, read);
			});
			return pending;
		}

		void PostBuild(Texture& a_texture, std::uint64_t a_revision, std::uint32_t a_top)
		{
			{
				std::shared_lock lock(g_hooksMutex);
				if (g_scheduler.post) {
					g_scheduler.post(a_texture.id, a_revision, a_top);
					return;
				}
			}
			std::scoped_lock lock(g_directMutex);
			g_direct.emplace_back(a_texture.id, a_top);
		}

		void PostUpgrade(Texture& a_texture, std::uint32_t a_top)
		{
			g_upgrades.fetch_add(1, std::memory_order_relaxed);
			PostBuild(a_texture, a_texture.nextRevision.fetch_add(1, std::memory_order_relaxed), a_top);
		}

		// A build of a_id has ended: the next upgrade takes its place, past those whose texture has gone.
		void StartNextUpgrade(TextureId a_id)
		{
			for (auto next = g_upgradeQueue.Finished(a_id); next; next = g_upgradeQueue.Finished(next->texture)) {
				if (const auto texture = Find(next->texture)) {
					PostUpgrade(*texture, next->top);
					return;
				}
			}
		}

		// The view's destructor has begun: nothing may name it from here on.
		void OnGone(std::uint64_t a_id)
		{
			std::shared_ptr<Texture> texture;
			std::shared_ptr<GraphWindows::Window> graphWindow;  // let go outside the texture's lock
			{
				std::unique_lock lock(g_mutex);
				const auto it = g_textures.find(a_id);
				if (it == g_textures.end())
					return;
				texture = std::move(it->second);
				g_textures.erase(it);
				g_shells.erase(texture->shell);
			}
			g_fullBytes.fetch_sub(texture->fullBytes, std::memory_order_relaxed);
			{
				std::scoped_lock state(texture->stateMutex);
				texture->shell = nullptr;
				g_residentBytes.fetch_sub(texture->residentBytes, std::memory_order_relaxed);
				texture->residentBytes = 0;
				graphWindow = std::move(texture->graphWindow);
				if (graphWindow)
					GraphWindows::NoteHidden(*graphWindow);
			}
			if (texture->residentTop.load(std::memory_order_acquire) != Policy::kNoWindow)
				g_withWindow.fetch_sub(1, std::memory_order_relaxed);
			std::scoped_lock lock(g_retiredMutex);
			g_retired.push_back(a_id);
		}

		bool StartsWith(std::string_view a_path, std::string_view a_prefix)
		{
			return a_path.size() >= a_prefix.size() && std::equal(a_prefix.begin(), a_prefix.end(), a_path.begin(), [](char a_a, char a_b) {
				return std::tolower(static_cast<unsigned char>(a_a)) == std::tolower(static_cast<unsigned char>(a_b));
			});
		}

		// BSResourceNiBinaryStream's constructor looks under Data: a stream's own name may carry the folder already.
		std::string OpenablePath(std::string a_name)
		{
			if (StartsWith(a_name, "data\\"))
				a_name.erase(0, 5);
			return a_name;
		}

		// What stays the engine's: what only native draws read, by folder.
		bool DeniedPath(std::string_view a_path)
		{
			for (const auto prefix : { "textures\\interface\\", "textures\\sky\\", "textures\\water\\", "textures\\effects\\", "textures\\cubemaps\\" }) {
				if (StartsWith(a_path, prefix))
					return true;
			}
			return false;
		}

		bool BlockCompressed(DXGI_FORMAT a_format)
		{
			switch (a_format) {
			case DXGI_FORMAT_BC1_UNORM:
			case DXGI_FORMAT_BC1_UNORM_SRGB:
			case DXGI_FORMAT_BC2_UNORM:
			case DXGI_FORMAT_BC2_UNORM_SRGB:
			case DXGI_FORMAT_BC3_UNORM:
			case DXGI_FORMAT_BC3_UNORM_SRGB:
			case DXGI_FORMAT_BC4_UNORM:
			case DXGI_FORMAT_BC4_SNORM:
			case DXGI_FORMAT_BC5_UNORM:
			case DXGI_FORMAT_BC5_SNORM:
			case DXGI_FORMAT_BC7_UNORM:
			case DXGI_FORMAT_BC7_UNORM_SRGB:
				return true;
			default:
				return false;
			}
		}

		// Reads the file's header into a description. Anything but a plain block-compressed 2D texture with mips stays the engine's.
		// Returns why it does, or null when it can stream.
		const char* WhyNotStreamable(const std::byte* a_file, std::uint32_t a_bytes, D3D11_TEXTURE2D_DESC& a_desc, std::uint32_t& a_headerBytes)
		{
			DirectX::TexMetadata meta{};
			if (a_bytes < kHeaderBytes || FAILED(DirectX::GetMetadataFromDDSMemory(a_file, a_bytes, DirectX::DDS_FLAGS_NONE, meta)))
				return "not a DDS file DirectXTex reads";
			if (meta.dimension != DirectX::TEX_DIMENSION_TEXTURE2D || meta.arraySize != 1 || meta.IsCubemap())
				return "a cube, array or 3D texture";
			if (!BlockCompressed(meta.format))
				return "not block-compressed";
			if (std::max(meta.width, meta.height) <= BaseSize())
				return "no larger than the smallest size";
			if (meta.mipLevels < 2)
				return "no mips";
			if (meta.width > kMaxDimension || meta.height > kMaxDimension)
				return "too large";
			const auto* words = reinterpret_cast<const std::uint32_t*>(a_file);
			if (words[0] != kDdsMagic)
				return "no DDS header";
			a_headerBytes = words[21] == kDx10FourCC ? kDx10HeaderBytes : kHeaderBytes;
			a_desc = {};
			a_desc.Width = static_cast<UINT>(meta.width);
			a_desc.Height = static_cast<UINT>(meta.height);
			a_desc.MipLevels = static_cast<UINT>(meta.mipLevels);
			a_desc.ArraySize = 1;
			a_desc.Format = meta.format;
			a_desc.SampleDesc.Count = 1;
			a_desc.Usage = D3D11_USAGE_DEFAULT;
			a_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			return nullptr;
		}

		// The block the engine's loader allocates (BSGraphics::Texture), holding the shell. Null: the engine's load goes ahead, for a_left.
		RE::BSGraphics::Texture* MakeShell(ID3D11Device* a_device, RE::NiBinaryStream* a_stream, void* a_header, const std::string& a_name, const char*& a_left)
		{
			// Only for a file that should have streamed. Most that stay the engine's are of a kind never streamed.
			const auto refuse = [&](const char* a_why, const std::string& a_path) -> RE::BSGraphics::Texture* {
				a_left = a_why;
				static Util::ReasonLog s_refused("[TextureStreaming] a texture is left to the engine's loader", spdlog::level::warn);
				s_refused.Report(std::format("{}: {}", a_path, a_why));
				return nullptr;
			};
			auto path = OpenablePath(a_name);
			if (path.empty() || DeniedPath(path)) {
				a_left = path.empty() ? "its stream has no file name" : "a folder that is never streamed";
				return nullptr;
			}
			std::array<std::byte, kDx10HeaderBytes> file{};
			RE::NiBinaryStream::BufferInfo info{};
			a_stream->get_info(info);
			if (info.totalSize < file.size()) {
				a_left = "smaller than a DDS header";
				return nullptr;
			}
			// The header comes from a stream of its own. The engine's load needs its stream untouched: it reads the whole file, and a rewind of
			// a stream already read did not give that back, so whatever was left to the engine failed to load.
			RE::BSResourceNiBinaryStream header(path.c_str());
			if (!header.good() || !header.read(reinterpret_cast<char*>(file.data()), static_cast<std::uint32_t>(file.size())))
				return refuse("its header could not be read", path);

			auto entry = std::make_shared<Texture>();
			if (const char* why = WhyNotStreamable(file.data(), static_cast<std::uint32_t>(file.size()), entry->desc, entry->headerBytes)) {
				a_left = why;
				return nullptr;
			}
			const auto bytes = BytesFrom(entry->desc, 0);
			if (!bytes || info.totalSize < entry->headerBytes + bytes)
				return refuse("its file is shorter than its header says", path);

			winrt::com_ptr<ID3D11Texture2D> texture;
			winrt::com_ptr<ID3D11ShaderResourceView> view;
			// The shell has no storage.
			if (!RenderGraph::Engine::Native::CreateStreamShell(entry->desc, texture.put(), view.put()))
				return refuse("native could not make its shell", path);
			entry->id = g_nextId.fetch_add(1, std::memory_order_relaxed);
			if (FAILED(RenderGraph::Engine::Native::StreamEnableView(view.get(), OnGone, entry->id)))
				return refuse("the device would not stream its shell", path);
			entry->path = std::move(path);
			entry->shell = view.get();
			entry->device.copy_from(a_device);
			entry->baseTop = Policy::BaseTop(entry->desc.Width, entry->desc.Height, entry->desc.MipLevels, BaseSize());
			entry->fullBytes = bytes;
			entry->bytesFrom.resize(entry->desc.MipLevels);
			for (std::uint32_t top = 0; top < entry->desc.MipLevels; ++top)
				entry->bytesFrom[top] = BytesFrom(entry->desc, top);
			if (a_header)
				std::memcpy(a_header, file.data() + 4, 0x7C);
			g_fullBytes.fetch_add(bytes, std::memory_order_relaxed);
			{
				std::unique_lock lock(g_mutex);
				g_textures[entry->id] = entry;
				g_shells[entry->shell] = entry;
			}
			if (FullMode())
				Build(*entry, 0);

			auto* block = static_cast<RE::BSGraphics::Texture*>(RE::malloc(sizeof(RE::BSGraphics::Texture)));
			std::memset(static_cast<void*>(block), 0, sizeof(RE::BSGraphics::Texture));
			block->texture = REX::W32::AsW32(texture.detach());
			block->resourceView = REX::W32::AsW32(view.detach());
			return block;
		}

		// The tick's sink: the finest footprint each texture was noted with this tick.
		class Sink final : public DemandSink
		{
		public:
			void Note(const ID3D11ShaderResourceView* a_view, float a_footprintLog2, DemandKind a_kind) override
			{
				++noted;
				if (auto texture = FindShell(a_view)) {
					auto& footprint = a_kind == DemandKind::Visible ? texture->visibleFootprint : texture->distanceFootprint;
					footprint = std::min(footprint, a_footprintLog2);
				}
			}
			std::uint64_t noted = 0;
		};

		// What the tick keeps between ticks.
		struct Controller
		{
			Policy::Pullback pullback;
			std::uint64_t outsideBytes = 0;  // device-local memory that is not ORG's allocator's: the swap chain, the driver
			std::uint64_t otherBytes = 0;    // what is not windows, smoothed
			const void* world = nullptr;     // an identity: the worldspace last seen
			std::uint32_t worldChangeTicks = 0;
			std::uint64_t frameTicks = 0;  // GraphWindows::FrameTicks at the last tick
			bool measured = false;
			std::uint64_t reportedBytes = 0;  // the highest use a report was written for
			bool reportedOver = false;        // use has been over the target since the last report of it
		};

		/** @brief What the controller reads of the device's memory: the driver's figures, and what CS's allocators hold. */
		struct MemoryReading
		{
			std::uint64_t heapSize = 0;      // the card's own VRAM
			std::uint64_t driverUsage = 0;   // the process's use of it, as the driver reports it
			std::uint64_t driverBudget = 0;  // what the driver offers this process of it
			std::uint64_t allocated = 0;     // device-local memory ORG's allocator took from the driver
			std::uint64_t used = 0;          // of which in use
			std::uint64_t overflow = 0;      // what is in system memory that wanted video memory, or may
			std::uint64_t slack = 0;         // free space in blocks that hold no windows
			std::uint64_t windowSlack = 0;   // and in the blocks windows live in
			bool clamped = false;            // the driver's use is at its budget: what is beyond it cannot be read
		};

		/** @brief BasicRHI's memory budget and ORG's allocator (Vram/GraphMemory.h). False when the driver reports no budget. */
		bool ReadMemory(MemoryReading& a_reading)
		{
			const auto heaps = Vram::GraphMemory::ReadHeaps();
			if (!heaps.local.valid || !heaps.local.budget)
				return false;
			a_reading.heapSize = heaps.local.capacity;
			a_reading.driverUsage = heaps.local.usage;
			a_reading.driverBudget = heaps.local.budget;
			// The spill pool's blocks hold the graph windows.
			const auto blocks = org::relocation::Mover::Get().Figures();
			a_reading.slack = blocks.freeBytes - std::min(blocks.freeBytes, blocks.spillFreeBytes);
			if (GraphWindows::Available())
				a_reading.windowSlack = blocks.spillFreeBytes;
			a_reading.allocated = heaps.local.allocatorBlocks;
			a_reading.used = heaps.local.allocatorUsed;
			// Spillable allocations placed in system memory: the windows past the budget.
			a_reading.overflow = Vram::GraphMemory::SpilledBytes();
			a_reading.clamped = heaps.local.usageAtBudget ||
			                    static_cast<double>(a_reading.driverUsage) >= static_cast<double>(a_reading.driverBudget) * kClampedShare;
			return true;
		}

		/**
		 * @brief What the windows may take: the shared target (Vram/Target.h) less what everything else uses. The windows are subtracted from the measured use
		 * rather than the use compared with the budget, so the controller knows how much room there is, not just that it ran out.
		 *
		 * This counts ORG's allocator itself, wherever its memory lies, because the driver's figures cannot show use beyond its budget. Past that
		 * budget the allocator places what can spill in system memory, and AMD's driver reports the device-local heap's use as the budget at
		 * most. While it does, what is not the allocator's cannot be read: use less the allocations would seem to rise each time a block is
		 * freed. So it keeps the value from before. BasicRHI's own flag says when the use is clamped. False when it cannot tell.
		 *
		 * Free space in memory blocks is use too, and the driver counts it. In the blocks the windows live in it grows as windows are given up,
		 * until the mover has emptied a block: counted in full, each window released would take room from the rest. So only a share of the
		 * windows' own size counts, about what stays free once the mover is done.
		 */
		bool MeasureAllowance(Controller& a_controller, std::uint64_t& a_allowance)
		{
			MemoryReading reading;
			if (!ReadMemory(reading))
				return false;
			const auto [heapSize, driverUsage, driverBudget, allocated, used, overflow, slack, windowSlack, clamped] = reading;

			const std::uint64_t outside = driverUsage > allocated ? driverUsage - allocated : 0;
			if (!clamped || !a_controller.measured)
				a_controller.outsideBytes = outside;
			const std::uint64_t resident = g_residentBytes.load(std::memory_order_relaxed);
			const std::uint64_t total = used + a_controller.outsideBytes + overflow + slack;
			std::uint64_t other = (total > resident ? total - resident : 0) + std::min(windowSlack, resident / kWindowSlackShare);
			// Cells on their way out, and memory released but not yet freed, make room without the windows' help.
			other -= std::min(other, Vram::Target().Releasing());
			other -= std::min(other, Vram::Target().PendingFrees());
			// A rise counts within a second or so, and a fall takes tens: a window just replaced is still held for a while, and a load's spike passes.
			if (!a_controller.measured)
				a_controller.otherBytes = other;
			else if (other > a_controller.otherBytes)
				a_controller.otherBytes += (other - a_controller.otherBytes) / 4;
			else
				a_controller.otherBytes -= (a_controller.otherBytes - other) / 20;
			a_controller.measured = true;

			const std::uint64_t cap = std::uint64_t(GetSettings().budgetMB) << 20;
			const std::uint64_t budget = Vram::Target().Budget(driverBudget);
			const std::uint64_t target = Vram::Target().Limit(driverBudget);
			a_allowance = Policy::Allowance({ budget, Vram::Target().Aim(driverBudget), Vram::Target().Highest(driverBudget), cap }, a_controller.otherBytes);

			g_cardBytes.store(heapSize, std::memory_order_relaxed);
			g_driverBudgetBytes.store(driverBudget, std::memory_order_relaxed);
			g_budgetBytes.store(budget, std::memory_order_relaxed);
			g_targetBytes.store(cap ? std::min(cap, target) : target, std::memory_order_relaxed);
			g_usedBytes.store(total + windowSlack, std::memory_order_relaxed);
			g_overflowBytes.store(overflow, std::memory_order_relaxed);
			g_otherBytes.store(a_controller.otherBytes, std::memory_order_relaxed);
			g_outsideBytes.store(a_controller.outsideBytes, std::memory_order_relaxed);
			g_allowanceBytes.store(a_allowance, std::memory_order_relaxed);
			return true;
		}

		std::uint32_t VisibleTop(const Texture& a_texture, float a_pullback)
		{
			std::uint32_t top = a_texture.baseTop;
			const auto largest = std::max(a_texture.desc.Width, a_texture.desc.Height);
			if (std::isfinite(a_texture.visibleFootprint))
				top = Policy::TopForFootprint(largest, a_texture.visibleFootprint + a_pullback, top);
			return top;
		}

		std::uint32_t DistanceTop(const Texture& a_texture, float a_pullback)
		{
			if (!std::isfinite(a_texture.distanceFootprint))
				return a_texture.baseTop;
			return Policy::TopForFootprint(std::max(a_texture.desc.Width, a_texture.desc.Height), a_texture.distanceFootprint + a_pullback, a_texture.baseTop);
		}

		// The window a texture's demand asks for at this pull-back. A holder that does not follow swaps stays pinned at full.
		std::uint32_t WantedTop(const Texture& a_texture, float a_distance, float a_visible)
		{
			if (a_texture.pinned.load(std::memory_order_relaxed) || FullMode())
				return 0;
			return LimitTop(a_texture, std::min(VisibleTop(a_texture, a_visible), DistanceTop(a_texture, a_distance)));
		}

		void DrainRetired()
		{
			std::vector<TextureId> retired;
			{
				std::scoped_lock lock(g_retiredMutex);
				retired.swap(g_retired);
			}
			for (const auto id : retired)
				g_upgradeQueue.Forget(id);
			std::shared_lock lock(g_hooksMutex);
			if (g_scheduler.retire)
				for (const auto id : retired)
					g_scheduler.retire(id);
		}

		void RunDirectBuilds()
		{
			std::vector<std::pair<TextureId, std::uint32_t>> builds;
			{
				std::scoped_lock lock(g_directMutex);
				builds.swap(g_direct);
			}
			for (const auto& [id, top] : builds)
				BuildWindow(id, top);
		}

		std::atomic<const void*> g_playerWorld{ nullptr };
		std::atomic<bool> g_worldTaskQueued{ false };

		// Where the player is: a form only the main thread may follow, so read there, once per tick at most. All interiors count as one place of
		// their own, and going from one to another is not a change: the plain wait for a downgrade covers it.
		void ReadPlayerWorld()
		{
			static const char interiors = 0;
			if (const auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton())) {
				// No cell while a load has the player between places: the place stays what it was.
				if (const auto* cell = player->GetParentCell())
					g_playerWorld.store(cell->IsInteriorCell() ? static_cast<const void*>(&interiors) : cell->GetRuntimeData().worldSpace, std::memory_order_relaxed);
			}
			g_worldTaskQueued.store(false, std::memory_order_relaxed);
		}

		void CheckWorld(Controller& a_controller)
		{
			if (const auto tasks = SKSE::GetTaskInterface(); tasks && !g_worldTaskQueued.exchange(true, std::memory_order_relaxed))
				tasks->AddTask(&ReadPlayerWorld);
			const void* world = g_playerWorld.load(std::memory_order_relaxed);
			if (world != a_controller.world) {
				// The first place the player is seen in is no change of place.
				if (a_controller.world) {
					a_controller.worldChangeTicks = kWorldChangeTicks;
					g_worldChanges.fetch_add(1, std::memory_order_relaxed);
					logger::info("[TextureStreaming] the worldspace changed: what is not wanted goes at once");
				}
				a_controller.world = world;
			} else if (a_controller.worldChangeTicks) {
				--a_controller.worldChangeTicks;
			}
		}

		void WriteTextures(const std::filesystem::path& a_path, const std::vector<std::shared_ptr<Texture>>& a_textures)
		{
			std::ofstream out(a_path);
			out << "path\twidth\theight\tbaseTop\tresident\twanted\tpending\tpendingTicks\tvisible\tdistance\tpinned\tfailed\tresidentBytes\twantedBytes\tfullBytes\tfullSide\tresidentSide\twantedSide\n";
			for (const auto& texture : a_textures) {
				const auto& t = *texture;
				const auto resident = t.residentTop.load(std::memory_order_acquire);
				const bool has = resident != Policy::kNoWindow;
				const auto side = [&](std::uint32_t a_top) { return std::max(std::max(t.desc.Width, t.desc.Height) >> a_top, 1u); };
				out << t.path << '\t' << t.desc.Width << '\t' << t.desc.Height << '\t' << t.baseTop << '\t' << (has ? static_cast<int>(resident) : -1) << '\t' << t.wantedTop << '\t'
				    << (t.pendingTop == Policy::kNoWindow ? -1 : static_cast<int>(t.pendingTop)) << '\t' << t.pendingTicks << '\t' << t.visibleFootprint << '\t' << t.distanceFootprint << '\t'
				    << t.pinned.load(std::memory_order_relaxed) << '\t' << t.failures.Count() << '\t' << (has ? t.bytesFrom[resident] : 0) << '\t'
				    << t.bytesFrom[t.wantedTop] << '\t' << t.fullBytes << '\t' << side(0) << '\t' << (has ? side(resident) : 0u) << '\t' << side(t.wantedTop) << '\n';
			}
			logger::info("[TextureStreaming] wrote {} textures to {}", a_textures.size(), Util::PathHelpers::ToUtf8(a_path));
		}

		// Why the texture's window has the size it has. The tick's thread, after the tick chose what each wants.
		const char* CauseOf(const Texture& a_texture)
		{
			const auto resident = a_texture.residentTop.load(std::memory_order_acquire);
			if (resident == Policy::kNoWindow)
				return a_texture.GaveUp() ? "nothing loaded, the file can't be read" : a_texture.baseRequested.load(std::memory_order_relaxed) ? "nothing loaded yet" :
				                                                                                                                                 "never asked for";
			if (a_texture.pinned.load(std::memory_order_relaxed))
				return "pinned to full size";
			if (resident >= a_texture.baseTop)
				return "at the smallest size";
			if (a_texture.wantedTop > resident)
				return "larger than wanted";
			return std::isfinite(a_texture.visibleFootprint) ? "wanted on screen" : "wanted by distance";
		}

		void WriteReport(std::string_view a_why, const std::vector<std::shared_ptr<Texture>>& a_textures)
		{
			std::vector<Report::Streamed> streamed;
			streamed.reserve(a_textures.size());
			for (const auto& texture : a_textures) {
				const auto& t = *texture;
				const auto resident = t.residentTop.load(std::memory_order_acquire);
				const bool has = resident != Policy::kNoWindow;
				streamed.push_back({ t.path, CauseOf(t), t.pinnedBy.load(std::memory_order_relaxed), has ? t.bytesFrom[resident] : 0, has ? t.bytesFrom[t.wantedTop] : 0, t.fullBytes });
			}
			Report::Write(a_why, GetStats(), streamed);
		}

		void WriteDumps(const std::vector<std::shared_ptr<Texture>>& a_textures)
		{
			decltype(g_dumps) dumps;
			{
				std::scoped_lock lock(g_dumpMutex);
				dumps.swap(g_dumps);
			}
			for (const auto& [path, done, report] : dumps) {
				WriteTextures(path, a_textures);
				if (report)
					WriteReport(report, a_textures);
				if (done)
					done(a_textures.size());
			}
		}

		// Writes the report when it tells something new: after a change of place has settled, when use first passes the target, and each time
		// use reaches a new high by this much, so that a slow leak shows as a row of reports with one figure growing.
		void ReportMemory(Controller& a_controller, const std::vector<std::shared_ptr<Texture>>& a_textures, bool a_settled)
		{
			constexpr std::uint64_t kNewHigh = 1ull << 30;
			const auto used = g_usedBytes.load(std::memory_order_relaxed);
			const auto target = g_targetBytes.load(std::memory_order_relaxed);
			const bool over = target && used > target;
			const char* why = nullptr;
			if (over && !a_controller.reportedOver)
				why = "use passed the target";
			else if (used >= a_controller.reportedBytes + kNewHigh)
				why = "use reached a new high";
			else if (a_settled)
				why = "the change of place has settled";
			// Use within a twentieth of the target is not back under it, so use that hovers there is reported once.
			if (over || used < target - target / 20)
				a_controller.reportedOver = over;
			if (!why)
				return;
			a_controller.reportedBytes = std::max(a_controller.reportedBytes, used);
			WriteReport(why, a_textures);
		}

		void Tick(Controller& a_controller)
		{
			ZoneScopedN("CS.TextureStreaming.Tick");
			DrainRetired();
			RunDirectBuilds();
			ReadRequestedTexels();
			const bool settling = a_controller.worldChangeTicks != 0;
			CheckWorld(a_controller);
			const bool settled = settling && a_controller.worldChangeTicks == 0;

			std::vector<std::shared_ptr<Texture>> textures;
			{
				std::shared_lock lock(g_mutex);
				textures.reserve(g_textures.size());
				for (const auto& [id, texture] : g_textures)
					textures.push_back(texture);
			}
			if (textures.empty()) {
				// Nothing to fit, but the report is of what is not streamed too.
				std::uint64_t allowance = 0;
				if (MeasureAllowance(a_controller, allowance))
					ReportMemory(a_controller, textures, settled);
				WriteDumps(textures);
				return;
			}

			// What the workers started of the last tick's upgrades is pending like what the tick posted. The rest is chosen anew.
			for (const auto& upgrade : g_upgradeQueue.Recall()) {
				if (const auto texture = Find(upgrade.texture)) {
					texture->pendingTop = upgrade.top;
					texture->pendingTicks = 0;
					texture->pace.upgradeTicks = 0;
				}
			}

			for (auto& texture : textures) {
				texture->distanceFootprint = std::numeric_limits<float>::infinity();
				texture->visibleFootprint = std::numeric_limits<float>::infinity();
			}
			Sink sink;
			{
				std::function<void(DemandSink&)> source;
				{
					std::shared_lock lock(g_hooksMutex);
					source = g_demandSource;
				}
				if (source)
					source(sink);
			}
			g_noted.store(sink.noted, std::memory_order_relaxed);

			const auto hasWindow = [](const Texture& a_texture) {
				return a_texture.residentTop.load(std::memory_order_acquire) != Policy::kNoWindow && !a_texture.GaveUp();
			};
			const int force = g_forceTop.load(std::memory_order_relaxed);
			std::uint64_t allowance = std::numeric_limits<std::uint64_t>::max();
			const bool bounded = MeasureAllowance(a_controller, allowance);
			auto& pullback = a_controller.pullback;
			if (force >= 0 || !bounded) {
				pullback = {};
			} else {
				Policy::StepPullback(pullback, allowance, GetSettings().visibleOffset, [&](float a_distance, float a_visible) {
					std::uint64_t bytes = 0;
					for (const auto& texture : textures) {
						if (hasWindow(*texture))
							bytes += texture->bytesFrom[WantedTop(*texture, a_distance, a_visible)];
						// One whose file can no longer be read keeps the window it has.
						else if (const auto resident = texture->residentTop.load(std::memory_order_acquire); resident != Policy::kNoWindow)
							bytes += texture->bytesFrom[resident];
					}
					return bytes;
				});
			}
			g_distancePullback.store(pullback.distance, std::memory_order_relaxed);
			g_visiblePullback.store(pullback.visible, std::memory_order_relaxed);

			struct Candidate
			{
				Texture* texture;
				std::uint32_t top;
				std::uint32_t short_;
				std::uint64_t bytes;  // an upgrade's: what it adds. A release's: what it frees.
				bool visible;         // what is on screen decides its size
				bool onScreen;        // coarser than what is on screen wants
			};
			std::uint64_t wantedBytes = 0, visibleBytes = 0, behind = 0;
			std::uint64_t committed = g_residentBytes.load(std::memory_order_relaxed);  // with what is on its way
			std::vector<Candidate> upgrades;
			std::vector<Candidate> downgrades;
			const bool noRoom = g_noRoom.load(std::memory_order_relaxed);
			std::vector<Texture*> failedBases;                            // to ask for again
			std::vector<std::pair<Texture*, std::uint32_t>> brokenFiles;  // to try again, with the window to ask for
			// Made windows are shown by frames, and a game without the focus draws next to none. A window that no frame could show is not lost:
			// asked for again and again, its copies would fill the memory.
			const auto frameTicks = GraphWindows::FrameTicks();
			const bool framesRan = std::exchange(a_controller.frameTicks, frameTicks) != frameTicks || !GraphWindows::Available();
			std::uint32_t releasesInFlight = 0;  // downgrades asked for and not there yet (kMaxDowngradesInFlight)
			for (auto& texture : textures) {
				auto& t = *texture;
				if (!hasWindow(t)) {
					t.wantedTop = t.baseTop;
					if (t.GaveUp()) {
						const auto resident = t.residentTop.load(std::memory_order_acquire);
						const auto top = resident == Policy::kNoWindow ? kBaseTop : WantedTop(t, pullback.distance, pullback.visible);
						if (++t.brokenTicks >= t.failures.BrokenWait() && top != resident)
							brokenFiles.emplace_back(&t, top);
						continue;
					}
					// A base window whose load failed is asked for again. Its first request came from whoever needs it (RequestBase).
					if (t.failures.Count() && t.residentTop.load(std::memory_order_acquire) == Policy::kNoWindow &&
						++t.pendingTicks >= kBaseAskAgainTicks)
						failedBases.push_back(&t);
					continue;
				}
				const auto resident = t.residentTop.load(std::memory_order_acquire);
				std::uint32_t wanted = WantedTop(t, pullback.distance, pullback.visible);
				if (force >= 0 && !t.pinned.load(std::memory_order_relaxed))
					wanted = LimitTop(t, static_cast<std::uint32_t>(force));
				t.wantedTop = wanted;
				wantedBytes += t.bytesFrom[wanted];
				// A pinned texture (a holder that keeps its first import: grass, tree LOD, the engine draw families) counts as on screen: its
				// upgrade to the full window loads whatever the allowance says, as a visible one's, or the holder would wait for it forever.
				const bool visible = t.pinned.load(std::memory_order_relaxed) ||
				                     (std::isfinite(t.visibleFootprint) && VisibleTop(t, pullback.visible) <= DistanceTop(t, pullback.distance));
				if (visible) {
					visibleBytes += t.bytesFrom[wanted];
					behind += wanted < resident ? 1u : 0u;
				}

				// What was asked for and not there yet stays asked for, unless it takes too long (the job failed or was replaced).
				if (t.pendingTop != Policy::kNoWindow) {
					t.pendingTicks += framesRan ? 1u : 0u;
					if (t.pendingTop != resident && t.pendingTicks < kAskAgainTicks) {
						const bool late = t.pendingTicks >= kInFlightTicks;
						if (t.pendingTop < resident) {
							committed += t.bytesFrom[t.pendingTop] - t.bytesFrom[resident];
							if (late)
								g_upgradeQueue.Forget(t.id);
						} else {
							releasesInFlight += late ? 0u : 1u;
						}
						continue;
					}
					g_upgradeQueue.Forget(t.id);
					t.pendingTop = Policy::kNoWindow;
					t.pendingTicks = 0;
				}
				auto action = Policy::Decide(resident, wanted, t.pace);
				if (force >= 0 && wanted != resident)
					action = wanted < resident ? Policy::Action::Upgrade : Policy::Action::Downgrade;
				if (a_controller.worldChangeTicks && wanted > resident)
					action = Policy::Action::Downgrade;
				if (action == Policy::Action::Upgrade)
					upgrades.push_back({ &t, wanted, resident - wanted, t.bytesFrom[wanted] - t.bytesFrom[resident], visible, visible || VisibleTop(t, pullback.visible) < resident });
				else if (action == Policy::Action::Downgrade)
					downgrades.push_back({ &t, wanted, 0, t.bytesFrom[resident] - t.bytesFrom[wanted], visible, false });
			}
			if (noRoom && failedBases.size() > kBaseTriesWithoutRoom) {
				// Those that wait longest, so that each has its turn.
				std::partial_sort(failedBases.begin(), failedBases.begin() + kBaseTriesWithoutRoom, failedBases.end(),
					[](const Texture* a_a, const Texture* a_b) { return a_a->pendingTicks > a_b->pendingTicks; });
				failedBases.resize(kBaseTriesWithoutRoom);
			}
			for (auto* texture : failedBases) {
				texture->pendingTicks = 0;
				PostBuild(*texture, texture->nextRevision.fetch_add(1, std::memory_order_relaxed), kBaseTop);
			}
			for (const auto& [texture, top] : brokenFiles) {
				texture->brokenTicks = 0;
				texture->pendingTop = Policy::kNoWindow;  // of before it was given up
				PostBuild(*texture, texture->nextRevision.fetch_add(1, std::memory_order_relaxed), top);
			}
			g_wantedBytes.store(wantedBytes, std::memory_order_relaxed);
			g_visibleBytes.store(visibleBytes, std::memory_order_relaxed);
			g_behind.store(behind, std::memory_order_relaxed);

			const auto post = [&](Candidate& a_candidate) {
				a_candidate.texture->pendingTop = a_candidate.top;
				a_candidate.texture->pendingTicks = 0;
				PostBuild(*a_candidate.texture, a_candidate.texture->nextRevision.fetch_add(1, std::memory_order_relaxed), a_candidate.top);
			};
			// The largest first. What does not fit has done its wait, so the next tick takes it.
			std::sort(downgrades.begin(), downgrades.end(), [](const Candidate& a_a, const Candidate& a_b) { return a_a.bytes > a_b.bytes; });
			for (auto& candidate : downgrades) {
				if (releasesInFlight >= kMaxDowngradesInFlight) {
					candidate.texture->pace.downgradeTicks = Policy::kDowngradeTicks;
					continue;
				}
				++releasesInFlight;
				g_downgrades.fetch_add(1, std::memory_order_relaxed);
				post(candidate);
			}
			if (committed > allowance) {
				// Over the allowance: the wait for a downgrade is off, and the largest surplus goes first. Only down to what is wanted: the
				// controller decides what that is, so a texture on screen is not released to make room for another.
				std::vector<Candidate> surplus;
				for (auto& texture : textures) {
					auto& t = *texture;
					const auto resident = t.residentTop.load(std::memory_order_acquire);
					if (!hasWindow(t) || t.pendingTop != Policy::kNoWindow || t.wantedTop <= resident)
						continue;
					surplus.push_back({ &t, t.wantedTop, 0, t.bytesFrom[resident] - t.bytesFrom[t.wantedTop], false, false });
				}
				std::sort(surplus.begin(), surplus.end(), [](const Candidate& a_a, const Candidate& a_b) { return a_a.bytes > a_b.bytes; });
				std::uint64_t over = committed - allowance;
				for (std::size_t i = 0; i < std::min(surplus.size(), kMaxReleasesPerTick) && over; ++i) {
					g_pressureDowngrades.fetch_add(1, std::memory_order_relaxed);
					post(surplus[i]);
					committed -= surplus[i].bytes;
					over -= std::min(over, surplus[i].bytes);
				}
			}
			// What is on screen first, then the furthest short. A texture can be on screen and get its size from a nearer object out of view, whose
			// material shares it. The rate caps what starts this tick, and the next tick takes the rest. What is on screen
			// loads whatever the allowance says: the controller has already stepped it down as far as the setting lets it. Another upgrade that does
			// not fit is skipped rather than ending the list: a smaller one may still.
			std::sort(upgrades.begin(), upgrades.end(), [](const Candidate& a_a, const Candidate& a_b) {
				return a_a.onScreen != a_b.onScreen ? a_a.onScreen : a_a.short_ > a_b.short_;
			});
			const std::uint64_t rate = std::uint64_t(GetSettings().rateMB) << 20;
			std::uint64_t uploadLeft = rate / 4;
			std::vector<Upgrade> chosen;
			chosen.reserve(upgrades.size());
			for (auto& candidate : upgrades) {
				if (candidate.bytes > uploadLeft && uploadLeft != rate / 4)
					break;
				if (noRoom && chosen.size() == kUpgradesWithoutRoom)
					break;
				if ((!candidate.visible || force >= 0) && (candidate.bytes > allowance || committed > allowance - candidate.bytes))
					continue;
				uploadLeft -= std::min(uploadLeft, candidate.bytes);
				committed += candidate.bytes;
				chosen.push_back({ candidate.texture->id, candidate.top });
			}
			// Each has done its wait: one that isn't started before the next tick is chosen again there.
			for (const auto& candidate : upgrades)
				candidate.texture->pace.upgradeTicks = Policy::kSettleTicks;
			for (const auto& upgrade : g_upgradeQueue.Offer(std::move(chosen))) {
				if (const auto texture = Find(upgrade.texture)) {
					texture->pendingTop = upgrade.top;
					texture->pendingTicks = 0;
					texture->pace.upgradeTicks = 0;
					PostUpgrade(*texture, upgrade.top);
				}
			}
			if (bounded)
				ReportMemory(a_controller, textures, settled);
			WriteDumps(textures);
		}

		// The tick reads files (direct builds) and waits on the texture locks, so it runs on the blocking lane. Each tick posts the next
		// one kTick after it ends, so ticks never overlap and the controller is theirs alone.
		void ScheduleTick()
		{
			const bool posted = ::RenderGraph::Frame::DetachAfter(kTick, ::RenderGraph::Frame::Executor::Streaming, "texture streaming tick", [] {
				// The scheduler keeps a job's exception to itself. Without a next tick, no window would be loaded or released any more.
				try {
					static Controller controller;
					Tick(controller);
				} catch (const std::exception& e) {
					RenderGraph::Fatal("texture streaming", std::format("the tick failed: {}", e.what()));
				}
				ScheduleTick();
			});
			if (!posted)
				logger::error("[TextureStreaming] the scheduler refused the tick: no more windows are loaded or released");
		}

		void StartTicks()
		{
			if (g_ticking.exchange(true))
				return;
			ScheduleTick();
		}

		// Shells need a renderer that schedules their windows and holds objects back until a base exists. Without one (DCLF off or forced off),
		// every first bind would load on the render thread, so the textures stay the engine's. The full chain needs neither.
		bool HasRenderer()
		{
			if (FullMode())
				return true;
			std::shared_lock lock(g_hooksMutex);
			return static_cast<bool>(g_scheduler.post);
		}
	}

	bool Enabled()
	{
		static const bool enabled = [] {
			if (REL::Module::IsVR())
				return false;
			const auto text = ::Switches::Value("CS_DCLF_TEX_STREAM");
			return text.empty() ? globals::features::textureStreaming.loaded : text != "0";
		}();
		return enabled;
	}

	bool Active()
	{
		return Enabled() && HasRenderer();
	}

	void SetSettings(const Settings& a_settings)
	{
		const auto settings = WithSwitches(a_settings);
		std::scoped_lock lock(g_settingsMutex);
		CurrentSettings() = settings;
	}

	Settings GetSettings()
	{
		std::scoped_lock lock(g_settingsMutex);
		return CurrentSettings();
	}

	bool FullMode()
	{
		static const bool full = Switches::On("CS_DCLF_TEX_STREAM_FULL");
		return full;
	}

	RE::BSGraphics::Texture* LoadShell(ID3D11Device* a_device, RE::NiBinaryStream* a_stream, void* a_header, const std::string& a_name, bool a_plain)
	{
		if (!Enabled())
			return nullptr;
		const char* left = "a load the engine asked for in another way";
		if (a_plain) {
			if (HasRenderer()) {
				// Also when this one is left to the engine: the tick writes the report that says how many were.
				StartTicks();
				if (auto* block = MakeShell(a_device, a_stream, a_header, a_name, left))
					return block;
			} else {
				left = "loaded before the renderer could stream";
			}
		}
		g_passedThrough.fetch_add(1, std::memory_order_relaxed);
		Report::NoteLeft(a_name, left);
		return nullptr;
	}

	void EngineLoaded(const std::string& a_name, HRESULT a_result, RE::BSGraphics::Texture* a_texture)
	{
		if (!Enabled())
			return;
		if (FAILED(a_result)) {
			g_engineFailures.fetch_add(1, std::memory_order_relaxed);
			logger::warn("[TextureStreaming] the engine's load of {} failed: {:#x}", a_name, static_cast<std::uint32_t>(a_result));
		} else if (a_texture && a_texture->texture) {
			// A report names a texture by this. No other thread has the texture yet.
			Util::SetResourceName(reinterpret_cast<ID3D11Resource*>(a_texture->texture), "%s", a_name.c_str());
		}
	}

	TextureId IdOf(const ID3D11ShaderResourceView* a_view)
	{
		if (!Enabled() || !a_view)
			return 0;
		const auto texture = FindShell(a_view);
		return texture ? texture->id : 0;
	}

	ID3D11ShaderResourceView* CurrentWindow(ID3D11ShaderResourceView* a_shell)
	{
		if (!Enabled() || !a_shell)
			return nullptr;
		return FindShell(a_shell) ? RenderGraph::Engine::Native::StreamGetWindow(a_shell) : nullptr;
	}

	ID3D11ShaderResourceView* CurrentWindow(ID3D11ShaderResourceView* a_shell, GraphWindow& a_graph)
	{
		a_graph = {};
		if (!Enabled() || !a_shell)
			return nullptr;
		const auto texture = FindShell(a_shell);
		if (!texture)
			return nullptr;
		// Both change under this lock.
		std::scoped_lock state(texture->stateMutex);
		auto* window = RenderGraph::Engine::Native::StreamGetWindow(a_shell);
		if (window && texture->graphWindow && GraphWindows::ViewOf(*texture->graphWindow) == window) {
			a_graph.index = GraphWindows::IndexOf(*texture->graphWindow);
			a_graph.owner = texture->graphWindow;
		}
		return window;
	}

	bool GraphWindowOf(ID3D11ShaderResourceView* a_shell, const ID3D11ShaderResourceView* a_window, GraphWindow& a_out)
	{
		if (!Enabled() || !a_shell || !a_window)
			return false;
		const auto texture = FindShell(a_shell);
		if (!texture)
			return false;
		std::scoped_lock state(texture->stateMutex);
		if (!texture->graphWindow || GraphWindows::ViewOf(*texture->graphWindow) != a_window)
			return false;
		a_out.index = GraphWindows::IndexOf(*texture->graphWindow);
		a_out.owner = texture->graphWindow;
		return true;
	}

	bool BaseReady(const ID3D11ShaderResourceView* a_view)
	{
		if (!Enabled() || !a_view)
			return true;
		const auto texture = FindShell(a_view);
		return !texture || texture->baseReady.load(std::memory_order_acquire);
	}

	bool TriesAgain(const ID3D11ShaderResourceView* a_view)
	{
		if (!Enabled() || !a_view)
			return false;
		const auto texture = FindShell(a_view);
		return texture && !texture->GaveUp();
	}

	TexelState FileTexel(const ID3D11ShaderResourceView* a_view, std::array<float, 4>& a_out)
	{
		if (!Enabled() || !a_view)
			return TexelState::NotStreamed;
		const auto texture = FindShell(a_view);
		if (!texture)
			return TexelState::NotStreamed;
		const auto state = texture->texelState.load(std::memory_order_acquire);
		if (state == TexelState::Ready)
			a_out = texture->texel;
		else if (state == TexelState::Pending && !texture->texelRequested.exchange(true, std::memory_order_acq_rel)) {
			std::scoped_lock lock(g_texelMutex);
			g_texelRequests.push_back(texture->id);
		}
		return state;
	}

	void RequestBase(const ID3D11ShaderResourceView* a_view)
	{
		if (!Enabled() || !a_view)
			return;
		const auto texture = FindShell(a_view);
		if (texture && !texture->baseReady.load(std::memory_order_acquire) && !texture->baseRequested.exchange(true, std::memory_order_acq_rel))
			PostBuild(*texture, kBaseRevision, kBaseTop);
	}

	bool PinFull(const ID3D11ShaderResourceView* a_view, const char* a_holder)
	{
		if (!Enabled() || !a_view)
			return true;
		const auto texture = FindShell(a_view);
		if (!texture || texture->failures.StopWaiting())
			return true;
		// Pinned even when the full window is there: the controller would shrink it once nothing on screen wants it.
		const bool first = !texture->pinned.load(std::memory_order_acquire);
		if (first) {
			std::scoped_lock state(texture->stateMutex);
			if (!texture->pinned.load(std::memory_order_relaxed))
				texture->pinnedBy.store(a_holder, std::memory_order_relaxed);
			texture->pinned.store(true, std::memory_order_release);
		}
		if (texture->residentTop.load(std::memory_order_acquire) == 0)
			return true;
		// Asked for once, and again every second while the window is not there: the controller's own requests (a step of a smaller
		// window, a release under pressure) are later revisions that replace this one.
		constexpr std::int64_t kAskAgainMs = 1000;
		const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
		auto asked = texture->pinAskedMs.load(std::memory_order_relaxed);
		if ((first || now - asked >= kAskAgainMs) && texture->pinAskedMs.compare_exchange_strong(asked, now, std::memory_order_relaxed))
			PostBuild(*texture, texture->nextRevision.fetch_add(1, std::memory_order_relaxed), 0);
		return false;
	}

	namespace
	{
		// A test's slow disk: what a late window looks like.
		void TestDelay()
		{
			static const std::uint32_t delay = SwitchNumber("CS_DCLF_TEX_STREAM_DELAY_MS", 0);
			if (delay)
				std::this_thread::sleep_for(std::chrono::milliseconds(delay));
		}
	}

	void BuildWindow(TextureId a_id, std::uint32_t a_top)
	{
		TestDelay();
		if (const auto texture = Find(a_id))
			Build(*texture, a_top);
	}

	std::shared_ptr<PendingWindow> BuildWindowAsync(TextureId a_id, std::uint32_t a_top)
	{
		TestDelay();
		const auto texture = Find(a_id);
		auto pending = texture ? BuildAsync(texture, a_top) : nullptr;
		StartNextUpgrade(a_id);
		return pending;
	}

	void SetScheduler(Scheduler a_scheduler)
	{
		std::unique_lock lock(g_hooksMutex);
		g_scheduler = std::move(a_scheduler);
	}

	void SetWindowListener(std::function<void(const ID3D11ShaderResourceView*)> a_listener)
	{
		std::unique_lock lock(g_hooksMutex);
		g_windowListener = std::move(a_listener);
	}

	void SetDemandSource(std::function<void(DemandSink&)> a_source)
	{
		std::unique_lock lock(g_hooksMutex);
		g_demandSource = std::move(a_source);
	}

	void NoteFeedback(std::uint64_t a_reported, std::uint64_t a_finer)
	{
		g_feedbackReported.fetch_add(a_reported, std::memory_order_relaxed);
		g_feedbackFiner.fetch_add(a_finer, std::memory_order_relaxed);
	}

	std::uint64_t WorldChanges()
	{
		return g_worldChanges.load(std::memory_order_relaxed);
	}

	bool Describe(const ID3D11ShaderResourceView* a_view, std::string& a_path, std::uint32_t& a_residentTop, std::uint32_t& a_wantedTop)
	{
		const auto texture = a_view ? FindShell(a_view) : nullptr;
		if (!texture)
			return false;
		a_path = texture->path;
		a_residentTop = texture->residentTop.load(std::memory_order_acquire);
		a_wantedTop = texture->wantedTop;
		return true;
	}

	std::string DescribeState(ID3D11ShaderResourceView* a_view)
	{
		const auto texture = a_view ? FindShell(a_view) : nullptr;
		if (!texture)
			return {};
		std::scoped_lock state(texture->stateMutex);
		winrt::com_ptr<ID3D11ShaderResourceView> window;
		window.attach(RenderGraph::Engine::Native::StreamGetWindow(a_view));
		const auto resident = texture->residentTop.load(std::memory_order_acquire);
		auto text = resident == Policy::kNoWindow ? std::string("streamed, nothing loaded") :
		                                            std::format("streamed, loaded from mip {} of {}", resident, texture->desc.MipLevels);
		text += !window                                                                             ? ", the device has no window for it" :
		        texture->graphWindow && GraphWindows::ViewOf(*texture->graphWindow) == window.get() ? ", its window is the render graph's" :
		                                                                                              ", its window is a D3D11 texture";
		if (texture->pinned.load(std::memory_order_relaxed))
			text += ", pinned to full size";
		if (texture->lastStep != BuildStep::None)
			text += std::format(", last build: {} from mip {}, {} ms ago", magic_enum::enum_name(texture->lastStep), texture->lastTop,
				std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - texture->lastStepAt).count());
		if (!texture->failure.empty())
			text += std::format(", last failure: {}", texture->failure);
		return text;
	}

	bool RequestDump(std::filesystem::path a_path, std::function<void(std::size_t)> a_done, const char* a_report)
	{
		if (!g_ticking.load(std::memory_order_acquire))
			return false;
		std::scoped_lock lock(g_dumpMutex);
		g_dumps.push_back({ std::move(a_path), std::move(a_done), a_report });
		return true;
	}

	void ForceTop(int a_top)
	{
		g_forceTop.store(a_top, std::memory_order_relaxed);
	}

	std::uint64_t BaseWindowsBuilt()
	{
		return g_baseBuilds.load(std::memory_order_relaxed);
	}

	Stats GetStats()
	{
		Stats stats;
		{
			std::shared_lock lock(g_mutex);
			stats.textures = g_textures.size();
			for (const auto& [id, texture] : g_textures)
				stats.pinned += texture->pinned.load(std::memory_order_relaxed) ? 1 : 0;
		}
		stats.withWindow = g_withWindow.load(std::memory_order_relaxed);
		stats.residentBytes = g_residentBytes.load(std::memory_order_relaxed);
		stats.wantedBytes = g_wantedBytes.load(std::memory_order_relaxed);
		stats.fullBytes = g_fullBytes.load(std::memory_order_relaxed);
		stats.windowsBuilt = g_windowsBuilt.load(std::memory_order_relaxed);
		stats.upgrades = g_upgrades.load(std::memory_order_relaxed);
		stats.downgrades = g_downgrades.load(std::memory_order_relaxed);
		stats.pressureDowngrades = g_pressureDowngrades.load(std::memory_order_relaxed);
		stats.bytesRead = g_bytesRead.load(std::memory_order_relaxed);
		stats.loadFailures = g_loadFailures.load(std::memory_order_relaxed);
		stats.passedThrough = g_passedThrough.load(std::memory_order_relaxed);
		stats.engineFailures = g_engineFailures.load(std::memory_order_relaxed);
		stats.noted = g_noted.load(std::memory_order_relaxed);
		stats.feedbackReported = g_feedbackReported.load(std::memory_order_relaxed);
		stats.feedbackFiner = g_feedbackFiner.load(std::memory_order_relaxed);
		stats.baseBuilds = g_baseBuilds.load(std::memory_order_relaxed);
		stats.baseReadMicroseconds = g_baseReadMicros.load(std::memory_order_relaxed);
		stats.baseCreateMicroseconds = g_baseCreateMicros.load(std::memory_order_relaxed);
		stats.otherBuilds = g_otherBuilds.load(std::memory_order_relaxed);
		stats.otherReadMicroseconds = g_otherReadMicros.load(std::memory_order_relaxed);
		stats.otherCreateMicroseconds = g_otherCreateMicros.load(std::memory_order_relaxed);
		const auto graph = GraphWindows::GetCounters();
		stats.graphWindows = graph.made;
		stats.graphInstallFrames = graph.installFrames;
		stats.cardBytes = g_cardBytes.load(std::memory_order_relaxed);
		stats.driverBudgetBytes = g_driverBudgetBytes.load(std::memory_order_relaxed);
		stats.budgetBytes = g_budgetBytes.load(std::memory_order_relaxed);
		stats.targetBytes = g_targetBytes.load(std::memory_order_relaxed);
		stats.usedBytes = g_usedBytes.load(std::memory_order_relaxed);
		stats.overflowBytes = g_overflowBytes.load(std::memory_order_relaxed);
		stats.otherBytes = g_otherBytes.load(std::memory_order_relaxed);
		stats.outsideBytes = g_outsideBytes.load(std::memory_order_relaxed);
		stats.allowanceBytes = g_allowanceBytes.load(std::memory_order_relaxed);
		stats.visibleBytes = g_visibleBytes.load(std::memory_order_relaxed);
		stats.distancePullback = g_distancePullback.load(std::memory_order_relaxed);
		stats.visiblePullback = g_visiblePullback.load(std::memory_order_relaxed);
		stats.behind = g_behind.load(std::memory_order_relaxed);
		return stats;
	}
}
