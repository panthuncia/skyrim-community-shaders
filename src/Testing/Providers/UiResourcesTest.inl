	// The test command "call scaleform.side-texture". UiResources.cpp includes this inside its namespace: it works on that file's textures.
	void RegisterSideTextureTest()
	{
#if !defined(CS_RELEASE_PROFILE)
		// A plugin's texture handed to GFx, as PNG icon injectors and live maps do. The plain call makes one on the side device,
		// inits a CS texture from it (it must get a view the replay can draw), then writes new contents into it as the plugin would.
		// "call scaleform.side-texture=check", some frames later, passes when those contents reached the CS texture: the watch read
		// them, the upload was applied, and the texture reads back as the new contents.
		::Testing::RegisterFeatureCommand("scaleform", "side-texture", [](const std::string& a_arg, std::string& a_error) {
			struct Held
			{
				winrt::com_ptr<ID3D11Texture2D> plugin;
				Texture* texture = nullptr;
				std::uint64_t updatesBefore = 0;
			};
			static Held s_held;
			constexpr UINT kSize = 64;
			constexpr std::uint32_t kFirst = 0xFF00FFFFu, kSecond = 0xFF20C040u;
			auto* device = Device();
			auto* context = Context();
			const auto* plugin = reinterpret_cast<const void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetTickCount64"));
			if (a_arg == "check") {
				if (!s_held.texture || !context) {
					a_error = "no side texture from an earlier call";
					return false;
				}
				const auto updates = g_sideCopyUpdates.load(std::memory_order_relaxed) - s_held.updatesBefore;
				auto* copy = s_held.texture->texture;
				const auto pending = copy ? PendingUploads(copy) : 0;
				// Read the CS texture back on the engine's device.
				std::uint32_t pixel = 0;
				bool read = false;
				if (copy) {
					D3D11_TEXTURE2D_DESC desc = s_held.texture->desc;
					desc.Usage = D3D11_USAGE_STAGING;
					desc.BindFlags = 0;
					desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
					winrt::com_ptr<ID3D11Texture2D> staging;
					if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, staging.put()))) {
						context->CopyResource(staging.get(), copy);
						D3D11_MAPPED_SUBRESOURCE mapped{};
						if (SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
							pixel = *static_cast<const std::uint32_t*>(mapped.pData);
							read = true;
							context->Unmap(staging.get(), 0);
						}
					}
				}
				logger::info("[ORG] Scaleform: side-texture check: {} content update(s) handed on, {} upload(s) pending, read back {} pixel 0x{:08X} (want 0x{:08X})",
					updates, pending, read ? "ok" : "failed", pixel, kSecond);
				Release(std::exchange(s_held.texture, nullptr));
				s_held.plugin = nullptr;
				if (!updates || pending) {
					a_error = fmt::format("the new contents did not reach the CS texture ({} updates, {} pending)", updates, pending);
					return false;
				}
				if (read && pixel != kSecond) {
					a_error = fmt::format("the CS texture reads 0x{:08X}, not the new contents", pixel);
					return false;
				}
				return true;
			}
			auto* renderer = g_renderer.load(std::memory_order_relaxed);
			if (!renderer || !device || !context) {
				a_error = "no renderer or device yet";
				return false;
			}
			std::vector<std::uint32_t> pixels(kSize * kSize, kFirst);
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = desc.Height = kSize;
			desc.MipLevels = desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			const D3D11_SUBRESOURCE_DATA data{ pixels.data(), kSize * 4, 0 };
			winrt::com_ptr<ID3D11Texture2D> pluginTexture;
			{
				// The engine device's create as another module calls it: native mode puts it on the side device.
				const Tripwire::ForeignDraws::OuterCaller caller(plugin);
				if (FAILED(device->CreateTexture2D(&desc, &data, pluginTexture.put())) || !pluginTexture) {
					a_error = "the plugin texture could not be made";
					return false;
				}
			}
			auto* texture = reinterpret_cast<Texture*>(CreateTexture(renderer));
			const bool init = TextureInitExternal(texture, pluginTexture.get());
			const auto made = texture->made;
			const bool view = texture->view != nullptr;
			const auto failure = texture->failed;
			const bool watched = texture->sideWatch != 0;
			logger::info("[ORG] Scaleform: side-texture test: plugin texture {} a handle; init {}, made {}, view {}, watched {}, failure \"{}\"",
				Tripwire::IsHandle(pluginTexture.get()) ? "is" : "is not", init, made, view, watched, FailureName(failure));
			if (!init || !view) {
				Release(texture);
				a_error = std::string("the texture got no view: ") + FailureName(failure);
				return false;
			}
			// The plugin writes new contents, on the engine's context as plugins do: it reaches the side immediate context.
			Release(std::exchange(s_held.texture, texture));
			s_held.plugin = pluginTexture;
			s_held.updatesBefore = g_sideCopyUpdates.load(std::memory_order_relaxed);
			std::ranges::fill(pixels, kSecond);
			{
				const Tripwire::ForeignDraws::OuterCaller caller(plugin);
				context->UpdateSubresource(pluginTexture.get(), 0, nullptr, pixels.data(), kSize * 4, 0);
			}
			return true;
		});
#endif
	}
