#include "RenderGraph/PassCapture.h"

#include "RenderGraph/Native/Native.h"

#include "Testing/Testing.h"
#include "Utils/FileSystem.h"
#include "Utils/Switches.h"

#include <Render/PassNotes.h>
#include <rhi.h>
#include <rhi_interop.h>

#include <fstream>
#include <mutex>
#include <set>
#include <unordered_map>

namespace RenderGraph::PassCapture
{
#if defined(CS_ORG_HAS_D3D12)
	namespace
	{
		constexpr auto kSwitch = "CS_ORG_PASS_CAPTURE";
		// The source text kept in memory. Past it a request is kept without its text.
		constexpr std::size_t kMostText = std::size_t(1536) << 20;

		std::filesystem::path Folder()
		{
			auto folder = Switches::Path("CS_ORG_PASS_CAPTURE_DIR");
			if (folder.empty())
				folder = ::Testing::RunDirectory() / "passes";
			return folder;
		}

		bool Asked(std::string_view a_passes, std::string_view a_name)
		{
			while (!a_passes.empty()) {
				const auto end = a_passes.find(';');
				const auto one = a_passes.substr(0, end);
				if (one.ends_with('*') ? a_name.starts_with(one.substr(0, one.size() - 1)) : one == a_name)
					return true;
				if (end == std::string_view::npos)
					break;
				a_passes.remove_prefix(end + 1);
			}
			return false;
		}

		std::uint64_t Hash(std::span<const std::byte> a_bytes)
		{
			std::uint64_t hash = 1469598103934665603ull;
			for (const auto byte : a_bytes)
				hash = (hash ^ std::to_integer<std::uint8_t>(byte)) * 1099511628211ull;
			return hash;
		}

		std::string Narrow(const std::wstring& a_text) { return Util::WStringToString(a_text); }

		/** @brief The compile request of every DXIL shader, by the hash of its code. */
		class Requests
		{
		public:
			void Add(const org::services::ShaderCompileRequest& a_request, const org::services::ShaderArtifact& a_artifact)
			{
				if (a_artifact.format != org::services::ShaderBinaryFormat::Dxil || a_artifact.binary.empty())
					return;
				nlohmann::json request{ { "source", a_request.sourceName }, { "entry", Narrow(a_request.entryPoint) }, { "target", Narrow(a_request.target) },
					{ "hv", Narrow(a_request.languageVersion) }, { "debugInfo", a_request.debugInfo }, { "warningsAsErrors", a_request.warningsAsErrors } };
				auto& defines = request["defines"] = nlohmann::json::array();
				for (const auto& define : a_request.defines)
					defines.push_back({ Narrow(define.name), Narrow(define.value) });
				auto& arguments = request["arguments"] = nlohmann::json::array();
				for (const auto& argument : a_request.arguments)
					arguments.push_back(Narrow(argument));
				auto& includes = request["includes"] = nlohmann::json::array();
				for (const auto& directory : a_request.includeDirectories)
					includes.push_back(Util::PathHelpers::ToUtf8(directory));
				auto& prefixes = request["prefixes"] = nlohmann::json::array();
				for (const auto& prefix : a_request.includePrefixes)
					prefixes.push_back({ prefix.prefix, Util::PathHelpers::ToUtf8(prefix.directory) });

				const auto code = Hash(a_artifact.binary), text = Hash(a_request.source);
				std::lock_guard lock(mutex);
				if (!texts.contains(text) && kept + a_request.source.size() <= kMostText) {
					kept += a_request.source.size();
					texts.emplace(text, std::string(reinterpret_cast<const char*>(a_request.source.data()), a_request.source.size()));
				}
				requests.insert_or_assign(code, std::pair{ request.dump(1, '\t', false, nlohmann::json::error_handler_t::replace), text });
			}

			// Writes <shader>.json, and <shader>.hlsl with the source as the compiler got it.
			void Write(std::span<const std::byte> a_code, std::filesystem::path a_shader)
			{
				std::lock_guard lock(mutex);
				const auto found = requests.find(Hash(a_code));
				if (found == requests.end()) {
					logger::warn("[Pass capture] no compile request is known for {}", Util::PathHelpers::ToUtf8(a_shader.filename()));
					return;
				}
				const auto write = [&](const char* a_extension, const std::string& a_text) {
					a_shader.replace_extension(a_extension);
					std::ofstream(a_shader, std::ios::binary) << a_text;
				};
				write(".json", found->second.first);
				if (const auto text = texts.find(found->second.second); text != texts.end())
					write(".hlsl", text->second);
				else
					logger::warn("[Pass capture] the source of {} was not kept: over {} MiB", Util::PathHelpers::ToUtf8(a_shader.filename()), kMostText >> 20);
			}

		private:
			std::mutex mutex;
			std::unordered_map<std::uint64_t, std::pair<std::string, std::uint64_t>> requests;  // JSON and its text's hash
			std::unordered_map<std::uint64_t, std::string> texts;
			std::size_t kept = 0;
		};

		Requests& AllRequests()
		{
			static Requests requests;
			return requests;
		}

		/** @brief Gives each asked pass a list of its own as it is recorded, and lists the names of all of them. */
		class Observer final : public org::PassNotes
		{
		public:
			explicit Observer(std::string a_passes) :
				passes(std::move(a_passes)) {}

			void Into(const rhi::CommandList& a_list) noexcept override { List() = &a_list; }
			rhi::notes::Sink* Begin(std::string_view a_pass, bool, bool) noexcept override
			{
				{
					std::lock_guard lock(mutex);
					names.emplace(a_pass);
				}
				return Asked(passes, a_pass) ? rhi::dx12::BeginPassCapture(*List(), std::string(a_pass).c_str()) : nullptr;
			}
			void End(rhi::notes::Sink* a_sink) noexcept override { rhi::dx12::EndPassCapture(a_sink); }
			bool WantsRuns() noexcept override { return false; }
			void Ran(std::string_view) noexcept override {}

			void WriteNames(const std::filesystem::path& a_path)
			{
				std::ofstream file(a_path, std::ios::binary);
				std::lock_guard lock(mutex);
				for (const auto& name : names)
					file << name << '\n';
			}

		private:
			static const rhi::CommandList*& List()
			{
				static thread_local const rhi::CommandList* list = nullptr;
				return list;
			}

			const std::string passes;
			std::mutex mutex;
			std::set<std::string, std::less<>> names;
		};

		/** @brief The game's shader sources and compiler beside the dumps, so that a replay can compile without the mod folder. */
		void CopySources(const std::filesystem::path& a_folder)
		{
			namespace fs = std::filesystem;
			std::error_code error;
			if (fs::exists(a_folder / "Shaders", error))
				return;
			const fs::path from = "Data/Shaders";
			std::uint32_t files = 0;
			for (fs::recursive_directory_iterator at(from, error), end; !error && at != end; at.increment(error)) {
				const auto extension = at->path().extension();
				if (!at->is_regular_file(error) || (extension != ".hlsl" && extension != ".hlsli" && extension != ".h"))
					continue;
				const auto to = a_folder / "Shaders" / at->path().lexically_relative(from);
				fs::create_directories(to.parent_path(), error);
				files += fs::copy_file(at->path(), to, fs::copy_options::overwrite_existing, error);
			}
			fs::create_directories(a_folder / "dxc", error);
			for (const char* library : { "dxcompiler.dll", "dxil.dll" })
				fs::copy_file(Util::PathHelpers::GetRuntimeDir() / library, a_folder / "dxc" / library, fs::copy_options::overwrite_existing, error);
			logger::info("[Pass capture] copied {} shader sources and DXC beside the dumps{}", files, error ? ": " + error.message() : std::string());
		}

		// Set once by Install.
		rhi::Device device;
		Observer* observer = nullptr;
		std::atomic<bool> told{ true };  // the last arm's result is in the log
	}

	void Install(rhi::Device a_device)
	{
		if (!Switches::IsSet(kSwitch))
			return;
		rhi::dx12::EnableCaptureTables(a_device);
		device = a_device;
		static Observer s_observer(Switches::Value(kSwitch));
		if (!org::PassNotes::Add(&s_observer)) {
			logger::error("[Pass capture] no room for another pass observer");
			return;
		}
		observer = &s_observer;
		logger::info("[Pass capture] on for '{}', into {}", Switches::Value(kSwitch), Util::PathHelpers::ToUtf8(Folder()));
	}

	org::services::ShaderCompiler::Inspector Inspect(org::services::ShaderCompiler::Inspector a_next)
	{
		if (!Switches::IsSet(kSwitch))
			return a_next;
		return [next = std::move(a_next)](const org::services::ShaderCompileRequest& a_request, const org::services::ShaderArtifact& a_artifact) {
			AllRequests().Add(a_request, a_artifact);
			if (next)
				next(a_request, a_artifact);
		};
	}

	bool Arm(const std::string& a_passes, std::string& a_error)
	{
		if (!observer) {
			a_error = "no pass capture is installed: it needs native D3D12, CS_ORG_PASS_CAPTURE=<passes> and a build with CS_GPU_LEDGER";
			return false;
		}
		const auto folder = Folder();
		std::error_code error;
		std::filesystem::create_directories(folder, error);
		if (error) {
			a_error = fmt::format("cannot make {}: {}", Util::PathHelpers::ToUtf8(folder), error.message());
			return false;
		}
		observer->WriteNames(folder / "passes.txt");
		CopySources(folder);
		rhi::dx12::PassCaptureRequest request;
		request.folder = Util::PathHelpers::ToUtf8(folder);
		request.passes = a_passes.empty() ? Switches::Value(kSwitch) : a_passes;
		request.shader = [](const void* a_code, std::size_t a_bytes, const char* a_path) {
			AllRequests().Write({ static_cast<const std::byte*>(a_code), a_bytes }, a_path);
		};
		if (!rhi::dx12::ArmPassCaptures(device, request)) {
			a_error = "BasicRHI refused the pass capture: the build has none (CS_GPU_LEDGER)";
			return false;
		}
		told = false;
		logger::info("[Pass capture] armed for '{}'", request.passes);
		return true;
	}

	bool Done()
	{
		if (!observer)
			return true;
		const bool done = !rhi::dx12::PassCapturesPending(device);
		if (done && !told.exchange(true))
			logger::info("[Pass capture] {}", rhi::dx12::DescribePassCaptures(device));
		return done;
	}
#else
	void Install(rhi::Device) {}
	org::services::ShaderCompiler::Inspector Inspect(org::services::ShaderCompiler::Inspector a_next) { return a_next; }
	bool Arm(const std::string&, std::string& a_error)
	{
		a_error = "this build has no D3D12";
		return false;
	}
	bool Done() { return true; }
#endif
}
