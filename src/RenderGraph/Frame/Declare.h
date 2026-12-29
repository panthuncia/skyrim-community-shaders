#pragma once

#include "RenderGraph/Frame/Birth.h"
#include "RenderGraph/Frame/Placement.h"
#include "RenderGraph/Frame/Variables.h"
#include "Utils/Setting.h"

#include <d3d11.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <vector>

namespace GraphResources
{
	class Resource;
	class StructuredBuffer;
	class Texture2D;
	class Texture3D;
	struct Options;
}

namespace org
{
	class RenderGraph;
}

namespace FrameAnchors
{
	struct ClientDesc;
	enum class Anchor : std::uint32_t;
}

/**
* @brief How features declare textures, buffers, programs and clients: once, at setup, as functions of frame variables
* (Frame/Variables.h) and their own CS::Setting fields. When a dependency changes, the next revision (Frame/Revision.h) makes the
* new versions, programs and registrations off the render thread, and they all switch in at one Begin. In the frame, read sizes
* and values from Revision::Adopted(), not from live settings or a twin's Desc(). See docs/development/org-passes.md.
*/
namespace RenderGraph::Frame
{
	struct Dependency
	{
		std::string_view frameVariable;  // a Vars::Var name, or empty
		CS::SettingVariableId setting = 0;
		std::size_t settingSize = 0;
	};

	template <class T>
	Dependency DependencyOf(Vars::Var<T> a_variable)
	{
		return { a_variable.name, 0, 0 };
	}

	template <class T>
	Dependency DependencyOf(const CS::Setting<T>& a_setting)
	{
		return { {}, a_setting.Id(), sizeof(T) };
	}

	using Dependencies = std::vector<Dependency>;

	/** @brief DependsOn(Vars::DisplaySize(), settings.gridSize, ...). A CS::Setting must be bound (CS::Setting::Bind). */
	template <class... D>
	Dependencies DependsOn(const D&... a_dependencies)
	{
		return { DependencyOf(a_dependencies)... };
	}

	/** @brief The values of one revision's variables. */
	class Inputs
	{
	public:
		template <class T>
		T Get(Vars::Var<T> a_variable) const;

		/** @brief The setting must fit Vars::Lane::SettingValue (32 bytes). */
		template <class T>
		T Get(const CS::Setting<T>& a_setting) const
		{
			T value{};
			ReadSetting(a_setting.Id(), &value, sizeof(T));
			return value;
		}

		/** @brief For a function that must not hold the setting, since its owner may be replaced. */
		template <class T>
		T SettingById(CS::SettingVariableId a_id) const
		{
			T value{};
			ReadSetting(a_id, &value, sizeof(T));
			return value;
		}

		/** @brief An org::services::VariableSnapshot, or null for the newest written values. */
		explicit Inputs(const void* a_snapshot) :
			snapshot(a_snapshot) {}

		/**
		 * @brief For a declaration's own functions. Reading a variable outside a_declared is logged as an error under a_reader, since its
		 * change would not evaluate the declaration again. Both must outlive the Inputs.
		 */
		Inputs(const void* a_snapshot, const std::vector<std::uint32_t>& a_declared, std::string_view a_reader) :
			snapshot(a_snapshot), declared(&a_declared), reader(a_reader) {}

		const void* Snapshot() const { return snapshot; }

	private:
		void ReadSetting(CS::SettingVariableId a_id, void* a_out, std::size_t a_size) const;
		void CheckDeclared(std::uint32_t a_index, std::string_view a_variable) const;

		const void* snapshot = nullptr;
		const std::vector<std::uint32_t>* declared = nullptr;
		std::string_view reader;
	};

	namespace Detail
	{
		struct TextureDeclaration;
		struct BufferDeclaration;
		struct ClientDeclaration;
	}

	/** @brief Keep it for as long as the feature uses the texture. Render thread. */
	template <class Twin>
	class DeclaredTexture
	{
	public:
		DeclaredTexture() = default;

		/** @brief The twin that passes declare and register. Its extent changes only at adoption. */
		Twin& operator*() const { return *twin; }
		Twin* operator->() const { return twin; }
		Twin* Get() const { return twin; }
		explicit operator bool() const { return twin != nullptr; }

		const std::shared_ptr<Detail::TextureDeclaration>& Declaration() const { return declaration; }

		DeclaredTexture(std::shared_ptr<Detail::TextureDeclaration> a_declaration, Twin* a_twin) :
			declaration(std::move(a_declaration)), twin(a_twin) {}

	private:
		std::shared_ptr<Detail::TextureDeclaration> declaration;
		Twin* twin = nullptr;
	};

	using DeclaredTexture2D = DeclaredTexture<GraphResources::Texture2D>;
	using DeclaredTexture3D = DeclaredTexture<GraphResources::Texture3D>;

	/**
	* @brief Only the extent may change between revisions, and a 2D texture's ArraySize. A new ArraySize needs new graph builds, so it
	* takes a few frames longer.
	*/
	using Texture2DDescFn = std::function<D3D11_TEXTURE2D_DESC(const Inputs&)>;
	using Texture3DDescFn = std::function<D3D11_TEXTURE3D_DESC(const Inputs&)>;

	/** @brief A new count makes a new version even at the same extent, as a reset does. */
	using RenewFn = std::function<std::uint64_t(const Inputs&)>;

	/**
	* @brief Render owner, at setup. Makes a versioned twin that follows a_dependencies; a_desc and a_renew may read only those.
	* Never null: whatever cannot be made is fatal.
	*
	* A Transient texture is written before it is read in every frame, so its versions may share memory with other transients under
	* ORG's frame placement. It is graph-only and born undefined, and its readers need a writer in their own stage.
	*
	* With a birth that writes (Zero, Value, Fill), the first version comes with the first revision after this call.
	*/
	DeclaredTexture2D DeclareTexture2D(std::string a_name, Dependencies a_dependencies, Texture2DDescFn a_desc, const GraphResources::Options& a_options,
		RenewFn a_renew = {});
	DeclaredTexture3D DeclareTexture3D(std::string a_name, Dependencies a_dependencies, Texture3DDescFn a_desc, const GraphResources::Options& a_options,
		RenewFn a_renew = {});

	/** @brief When a declared texture exists. While it doesn't, it keeps its slot and published id at its smallest extent. Empty: always. */
	struct Existence
	{
		Dependencies dependencies;
		std::function<bool(const Inputs&)> on;
	};

	/** @brief True while all the settings are on. Keeps only their ids, since a feature object can be replaced later. */
	template <class... S>
	Existence ExistsWhen(const CS::Setting<bool>& a_setting, const S&... a_settings)
	{
		Existence existence;
		existence.dependencies = DependsOn(a_setting, a_settings...);
		existence.on = [ids = std::array{ a_setting.Id(), a_settings.Id()... }](const Inputs& a_inputs) {
			for (const auto id : ids)
				if (!a_inputs.SettingById<bool>(id))
					return false;
			return true;
		};
		return existence;
	}

	inline Existence ExistsWhen(Vars::Var<bool> a_variable)
	{
		return { DependsOn(a_variable), [a_variable](const Inputs& a_inputs) { return a_inputs.Get(a_variable); } };
	}

	/** @brief a_on may read only a_dependencies. */
	inline Existence ExistsWhen(Dependencies a_dependencies, std::function<bool(const Inputs&)> a_on)
	{
		return { std::move(a_dependencies), std::move(a_on) };
	}

	struct SizedDesc2D
	{
		Dependencies dependencies;
		Texture2DDescFn desc;
	};

	/** @brief a_desc at the display size divided by a_divisor, at least one texel. */
	SizedDesc2D DisplaySized(D3D11_TEXTURE2D_DESC a_desc, std::uint32_t a_divisor = 1);

	/** @brief The same for the render size: for what the world draws before the upscale. */
	SizedDesc2D RenderSized(D3D11_TEXTURE2D_DESC a_desc, std::uint32_t a_divisor = 1);

	/** @brief A mip count of 0 (the whole chain) is fatal with an existence rule, since the chain would change with the extent. */
	DeclaredTexture2D DeclareTexture2D(std::string a_name, SizedDesc2D a_desc, const GraphResources::Options& a_options, Existence a_exists = {});

	DeclaredTexture2D DeclareTexture2D(std::string a_name, Dependencies a_dependencies, Texture2DDescFn a_desc, const GraphResources::Options& a_options,
		Existence a_exists);
	DeclaredTexture3D DeclareTexture3D(std::string a_name, Dependencies a_dependencies, Texture3DDescFn a_desc, const GraphResources::Options& a_options,
		Existence a_exists);

	namespace Detail
	{
		struct TransientDeclaration;
	}

	/**
	* @brief A texture whose description follows variables but that has no versions: each registration of its client makes its own, which
	* shares memory with that stage's other transients. The client depends on Depends(), keys on ExtentAt() and calls Make with the
	* key's extent. It is written before it is read in one run of one stage, and never published. Render thread.
	*
	* Prefer a DeclareTexture2D/3D with a Transient lifetime: a resize then needs no new registration.
	*/
	template <class Twin>
	class DeclaredTransient
	{
	public:
		/** @brief Width, height, and depth (3D) or slice count (2D). */
		using Extent = std::array<std::uint32_t, 3>;

		DeclaredTransient() = default;
		explicit DeclaredTransient(std::shared_ptr<Detail::TransientDeclaration> a_declaration) :
			declaration(std::move(a_declaration)) {}

		explicit operator bool() const { return declaration != nullptr; }

		const std::string& Name() const;

		const Dependencies& Depends() const;

		/** @brief For the client's key. */
		Extent ExtentAt(const Inputs& a_values) const;

		/** @brief The extent the frame's builds were made with. */
		Extent AdoptedExtent() const;

		/** @brief A new transient for one registration. Never null. */
		std::shared_ptr<Twin> Make(const Extent& a_extent) const;

	private:
		std::shared_ptr<Detail::TransientDeclaration> declaration;
	};

	using DeclaredTransient2D = DeclaredTransient<GraphResources::Texture2D>;
	using DeclaredTransient3D = DeclaredTransient<GraphResources::Texture3D>;

	/**
	* @brief Render owner, at setup. a_options.lifetime is Transient, or History to keep it out of the pool (a diagnostic). As for
	* DeclareTexture2D, only the extent may change.
	*/
	DeclaredTransient2D DeclareTransient2D(std::string a_name, SizedDesc2D a_desc, const GraphResources::Options& a_options);
	DeclaredTransient3D DeclareTransient3D(std::string a_name, Dependencies a_dependencies, Texture3DDescFn a_desc, const GraphResources::Options& a_options);

	/** @brief Call from the client's registerResources. Null entries are skipped. */
	void RegisterTransients(org::RenderGraph& a_graph, const std::vector<const GraphResources::Resource*>& a_transients);

	namespace Detail
	{
		/** @brief Logs what RegisterTransients registered on this thread since the last call. */
		void LogBuildTransients(std::string_view a_build);
	}

	/** @brief Keep it for as long as the feature uses the buffer. Render thread. */
	class DeclaredBuffer
	{
	public:
		DeclaredBuffer() = default;

		/** @brief The twin. Declare its slot (BufferVersions()), never Graph(), so that a new element count needs no build. */
		GraphResources::StructuredBuffer& operator*() const { return *twin; }
		GraphResources::StructuredBuffer* operator->() const { return twin; }
		GraphResources::StructuredBuffer* Get() const { return twin; }
		explicit operator bool() const { return twin != nullptr; }

		const std::shared_ptr<Detail::BufferDeclaration>& Declaration() const { return declaration; }

		DeclaredBuffer(std::shared_ptr<Detail::BufferDeclaration> a_declaration, GraphResources::StructuredBuffer* a_twin) :
			declaration(std::move(a_declaration)), twin(a_twin) {}

	private:
		std::shared_ptr<Detail::BufferDeclaration> declaration;
		GraphResources::StructuredBuffer* twin = nullptr;
	};

	/** @brief Only ByteWidth may change between revisions, by whole elements. */
	using BufferDescFn = std::function<D3D11_BUFFER_DESC(const Inputs&)>;

	/**
	* @brief Render owner, at setup. Like DeclareTexture2D, for a structured buffer. It may be born Zero, Unset or Undefined, and may not
	* be transient.
	*/
	DeclaredBuffer DeclareBuffer(std::string a_name, Dependencies a_dependencies, BufferDescFn a_desc, const GraphResources::Options& a_options);

	/** @brief Keep it for as long as the client follows its dependencies. Dropping it leaves the registration as it is. */
	class DeclaredClient
	{
	public:
		DeclaredClient() = default;
		explicit DeclaredClient(std::shared_ptr<Detail::ClientDeclaration> a_declaration) :
			declaration(std::move(a_declaration)) {}

		bool Registered() const;

		explicit operator bool() const { return declaration != nullptr; }

		const std::shared_ptr<Detail::ClientDeclaration>& Declaration() const { return declaration; }

	private:
		std::shared_ptr<Detail::ClientDeclaration> declaration;
	};

	/**
	* @brief The registration a run uses now, with its state. Keep it for one frame at most. When it doesn't draw, Reason says why:
	* Unregistered means that the client's key is empty.
	*/
	template <class State>
	class Held
	{
	public:
		Held() = default;
		Held(std::shared_ptr<State> a_state, FrameAnchors::Placement a_placement) :
			state(std::move(a_state)), placement(a_placement) {}

		State* operator->() const { return state.get(); }
		template <class S = State>
			requires(!std::is_void_v<S>)
		S& operator*() const
		{
			return *state;
		}
		State* Get() const { return state.get(); }
		const std::shared_ptr<State>& Shared() const { return state; }
		/** @brief Whether a state is held, or for a client without one, whether its registration draws. */
		explicit operator bool() const
		{
			if constexpr (std::is_void_v<State>)
				return placement.draws;
			else
				return state != nullptr;
		}

		const FrameAnchors::Placement& Placement() const { return placement; }
		bool Draws() const { return placement.draws; }
		/** @brief A stage takes the work, but its schedule does not hold the client yet. */
		bool Lagging() const { return placement.InStage() && !placement.draws; }
		FrameAnchors::Reason Reason() const { return placement.reason; }
		/** @brief FrameAnchors::ClientDesc::generation, 0 when none is held. */
		std::uint64_t Generation() const { return placement.draws ? placement.generation : 0; }

	private:
		std::shared_ptr<State> state;
		FrameAnchors::Placement placement;
	};

	namespace Detail
	{
		using ErasedKey = std::shared_ptr<const void>;
		using ErasedState = std::shared_ptr<const void>;
		struct ClientFunctions
		{
			std::function<ErasedKey(const Inputs&)> key;  // null: no client
			std::function<bool(const void*, const void*)> equal;
			std::function<bool(const void*, FrameAnchors::ClientDesc&)> make;  // exactly one of make and makeState is set
			// Null is fatal. Declare sets the generation.
			std::function<ErasedState(const void*, FrameAnchors::ClientDesc&)> makeState;
			std::function<void(const void*, const ErasedState&)> adopted;  // may be empty
		};
		DeclaredClient DeclareClient(std::string a_id, Dependencies a_dependencies, ClientFunctions a_functions);

		struct ErasedHeld
		{
			ErasedState state;
			FrameAnchors::Placement placement;
		};
		ErasedHeld HeldOf(ClientDeclaration* a_client, FrameAnchors::Anchor a_anchor);
		ErasedState AdoptedOf(const ClientDeclaration* a_client);

		template <class State>
		std::shared_ptr<State> StateOf(const ErasedState& a_state)
		{
			return std::static_pointer_cast<State>(std::const_pointer_cast<void>(a_state));
		}
	}

	/** @brief A client with a state per registration, kept until no build and no schedule holds that registration. */
	template <class State>
	class DeclaredClientOf : public DeclaredClient
	{
	public:
		DeclaredClientOf() = default;
		explicit DeclaredClientOf(DeclaredClient a_client) :
			DeclaredClient(std::move(a_client)) {}

		/** @brief Render owner. The registration a run of a_anchor uses now. With Count, any open stage that holds the client. */
		::RenderGraph::Frame::Held<State> Held(FrameAnchors::Anchor a_anchor) const
		{
			auto held = Detail::HeldOf(Declaration().get(), a_anchor);
			return ::RenderGraph::Frame::Held<State>(Detail::StateOf<State>(held.state), held.placement);
		}

		/** @brief Render thread. The state of the adopted revision's registration, or null when it has none. */
		std::shared_ptr<State> Adopted() const { return Detail::StateOf<State>(Detail::AdoptedOf(Declaration().get())); }
	};

	namespace Detail
	{
		template <class Key, class State>
		struct ClientCalls
		{
			using Make = std::function<std::shared_ptr<State>(const Key&, FrameAnchors::ClientDesc&)>;
			using Adopted = std::function<void(const Key&, State&)>;
		};

		template <class Key>
		struct ClientCalls<Key, void>
		{
			using Make = std::function<bool(const Key&, FrameAnchors::ClientDesc&)>;
			using Adopted = std::function<void(const Key&)>;
		};
	}

	/**
	* @brief Render owner, at setup: the one way to register a client. a_key gives what the registration depends on, or nothing for no
	* client. a_make fills the registration for a key, and with a State returns its state, such as its build or its passes' shapes.
	* A new key registers the client again when a revision starts, and the revision waits for the stage builds that hold it.
	*
	* Until then the frame runs the older registration with its own passes and commit. So a commit captures what its registration was
	* made with, and reads shared state only for the frame's values. `active` is asked of the newest registration.
	*
	* a_adopted runs once per registration, at the Begin from which the frame uses it. Use it to switch in what the frame binds outside
	* the graph. It needs a key made of variables only: another key may never match the adopted values.
	*/
	template <class Key, class State = void>
	DeclaredClientOf<State> DeclareClient(std::string a_id, Dependencies a_dependencies, std::function<std::optional<Key>(const Inputs&)> a_key,
		typename Detail::ClientCalls<Key, State>::Make a_make, typename Detail::ClientCalls<Key, State>::Adopted a_adopted = {})
	{
		Detail::ClientFunctions functions;
		functions.key = [key = std::move(a_key)](const Inputs& a_inputs) -> Detail::ErasedKey {
			auto value = key(a_inputs);
			if (!value)
				return nullptr;
			return std::make_shared<const Key>(std::move(*value));
		};
		functions.equal = [](const void* a_left, const void* a_right) { return *static_cast<const Key*>(a_left) == *static_cast<const Key*>(a_right); };
		if constexpr (std::is_void_v<State>) {
			functions.make = [make = std::move(a_make)](const void* a_keyValue, FrameAnchors::ClientDesc& a_out) { return make(*static_cast<const Key*>(a_keyValue), a_out); };
			if (a_adopted)
				functions.adopted = [adopted = std::move(a_adopted)](const void* a_keyValue, const Detail::ErasedState&) { adopted(*static_cast<const Key*>(a_keyValue)); };
		} else {
			functions.makeState = [make = std::move(a_make)](const void* a_keyValue, FrameAnchors::ClientDesc& a_out) -> Detail::ErasedState {
				return make(*static_cast<const Key*>(a_keyValue), a_out);
			};
			if (a_adopted)
				functions.adopted = [adopted = std::move(a_adopted)](const void* a_keyValue, const Detail::ErasedState& a_state) {
					adopted(*static_cast<const Key*>(a_keyValue), *Detail::StateOf<State>(a_state));
				};
		}
		return DeclaredClientOf<State>(Detail::DeclareClient(std::move(a_id), std::move(a_dependencies), std::move(functions)));
	}

	namespace Detail
	{
		struct ProgramDeclaration;
		using ErasedProgram = std::shared_ptr<const void>;
		struct ProgramFunctions
		{
			std::function<ErasedKey(const Inputs&)> key;
			std::function<bool(const void*, const void*)> equal;
			std::function<ErasedProgram(const void*)> build;  // any thread. Null is a failed build
		};
		std::shared_ptr<ProgramDeclaration> DeclareProgram(std::string a_name, Dependencies a_dependencies, ProgramFunctions a_functions);
		ErasedProgram ProgramFor(const ProgramDeclaration* a_program, const Inputs& a_values);
		ErasedProgram AdoptedProgram(const ProgramDeclaration* a_program);
	}

	/** @brief Keep it for as long as the feature uses the program. */
	template <class P>
	class DeclaredProgram
	{
	public:
		DeclaredProgram() = default;
		explicit DeclaredProgram(std::shared_ptr<Detail::ProgramDeclaration> a_declaration) :
			declaration(std::move(a_declaration)) {}

		/** @brief Render thread. The program for a revision's values, for a client's key or make function or a texture's description. */
		std::shared_ptr<const P> For(const Inputs& a_values) const
		{
			return std::static_pointer_cast<const P>(Detail::ProgramFor(declaration.get(), a_values));
		}

		const std::shared_ptr<Detail::ProgramDeclaration>& Declaration() const { return declaration; }

		explicit operator bool() const { return declaration != nullptr; }

	private:
		std::shared_ptr<Detail::ProgramDeclaration> declaration;
	};

	/**
	* @brief Render owner, at setup. For clients that learn which programs they need only while they are made (ProgramSet::Want). While
	* a_ready is false the revision does not start; it runs again when the wanted programs are built. Without this the client's old
	* registration could draw into textures that the revision takes away.
	*/
	void DeclareStartCheck(std::string_view a_name, const Dependencies& a_dependencies, std::function<bool(const Inputs&)> a_ready);

	/**
	* @brief Render owner, at setup. A program as a function of a_dependencies: a_key gives what it is built from (defines, a sample
	* count), and a_build builds it on the programs lane (ProgramService.h). A revision waits for its programs, so a compile never
	* blocks a Begin. Built programs are kept for the session, and a failed build is fatal.
	*
	* a_key runs only when a dependency changed, so it reads state outside CS through an Observed (Frame/Observed.h) it depends on.
	*/
	template <class KeyFn, class BuildFn>
	auto DeclareProgram(std::string a_name, Dependencies a_dependencies, KeyFn a_key, BuildFn a_build)
	{
		using Key = std::decay_t<std::invoke_result_t<KeyFn&, const Inputs&>>;
		using Built = std::decay_t<std::invoke_result_t<BuildFn&, const Key&>>;
		using ProgramType = std::remove_const_t<typename Built::element_type>;
		Detail::ProgramFunctions functions;
		functions.key = [key = std::move(a_key)](const Inputs& a_inputs) mutable -> Detail::ErasedKey { return std::make_shared<const Key>(key(a_inputs)); };
		functions.equal = [](const void* a_left, const void* a_right) { return *static_cast<const Key*>(a_left) == *static_cast<const Key*>(a_right); };
		functions.build = [build = std::move(a_build)](const void* a_keyValue) mutable -> Detail::ErasedProgram {
			std::shared_ptr<const ProgramType> program = build(*static_cast<const Key*>(a_keyValue));
			return program;
		};
		return DeclaredProgram<ProgramType>(Detail::DeclareProgram(std::move(a_name), std::move(a_dependencies), std::move(functions)));
	}

	namespace Detail
	{
		Vars::Var<std::uint32_t> DeriveFromSetting(std::string_view a_name, const Dependency& a_setting, std::function<std::uint32_t(const void*)> a_fn);
	}

	/**
	* @brief Render thread, at setup. A frame variable computed from one bound setting. It fires only when the result changes, so a
	* declaration on it ignores edits that keep the result. Declaring a name again returns the first variable.
	*/
	template <class T>
	Vars::Var<std::uint32_t> DeriveFromSetting(std::string_view a_name, const CS::Setting<T>& a_setting, std::function<std::uint32_t(const T&)> a_fn)
	{
		return Detail::DeriveFromSetting(a_name, DependencyOf(a_setting), [fn = std::move(a_fn)](const void* a_bytes) {
			T value{};
			std::memcpy(&value, a_bytes, sizeof(T));
			return fn(value);
		});
	}

	/** @brief What the frame reads: the adopted revision's variables, and the declared textures as they are bound. */
	class AdoptedRevision
	{
	public:
		/** @brief Null before the first revision that built it is adopted. */
		template <class P>
		std::shared_ptr<const P> Program(const DeclaredProgram<P>& a_program) const
		{
			return std::static_pointer_cast<const P>(Detail::AdoptedProgram(a_program.Declaration().get()));
		}

		template <class T>
		T Get(Vars::Var<T> a_variable) const
		{
			return Values().Get(a_variable);
		}

		template <class T>
		T Get(const CS::Setting<T>& a_setting) const
		{
			return Values().Get(a_setting);
		}

		/** @brief The bound version's width, height, and depth (3D) or slice count (2D). */
		template <class Twin>
		std::array<std::uint32_t, 3> Extent(const DeclaredTexture<Twin>& a_texture) const
		{
			return ExtentOf(a_texture.Declaration().get());
		}

		/** @brief The bound version, for a commit to hand to NoteWritten from its executed callback. */
		template <class Twin>
		const void* Version(const DeclaredTexture<Twin>& a_texture) const
		{
			return VersionOf(a_texture.Declaration().get());
		}

		/** @brief Whether a submitted run wrote the bound version (NoteWritten). If not, it holds only its birth. */
		template <class Twin>
		bool Written(const DeclaredTexture<Twin>& a_texture) const
		{
			return WrittenOf(a_texture.Declaration().get());
		}

		template <class Twin>
		bool Has(const DeclaredTexture<Twin>& a_texture) const
		{
			return static_cast<bool>(a_texture);
		}

		std::uint32_t Elements(const DeclaredBuffer& a_buffer) const;

		const void* Version(const DeclaredBuffer& a_buffer) const;

		bool Written(const DeclaredBuffer& a_buffer) const;

		bool Has(const DeclaredBuffer& a_buffer) const { return static_cast<bool>(a_buffer); }

		/** @brief For a function that also reads a revision being made. The newest written values before the first adoption. */
		Inputs Values() const;

	private:
		std::array<std::uint32_t, 3> ExtentOf(const Detail::TextureDeclaration* a_texture) const;
		const void* VersionOf(const Detail::TextureDeclaration* a_texture) const;
		bool WrittenOf(const Detail::TextureDeclaration* a_texture) const;
	};

	namespace Detail
	{
		void NoteWritten(TextureDeclaration* a_texture, const void* a_version);
	}

	/** @brief Render thread, in a client's executed callback: the submitted run wrote a_version. Ignored when that is no longer bound. */
	template <class Twin>
	void NoteWritten(const DeclaredTexture<Twin>& a_texture, const void* a_version)
	{
		Detail::NoteWritten(a_texture.Declaration().get(), a_version);
	}

	void NoteWritten(const DeclaredBuffer& a_buffer, const void* a_version);
}

namespace RenderGraph::Frame::Revision
{
	/** @brief Render thread. */
	const Frame::AdoptedRevision& Adopted();
}
