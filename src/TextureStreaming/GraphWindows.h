#pragma once

#include "TextureStreaming/Streamer.h"

#include <d3d11.h>
#include <rhi_allocator.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

/**
* @brief Texture streaming's windows as ORG textures: images from ORG's allocator, wrapped for D3D11 so the shell can name them, and imported
* so DCLF binds them by index.
*
* A worker builds a window with its mips as the wrap's initial data. Nothing waits for the upload. Once the mips are in, a lane installs a
* texture's first window, which nothing draws yet, and the render thread installs the others after a Present. It is Static from then on. Windows built before the graph is up are D3D11's.
*/
namespace TextureStreaming::GraphWindows
{
	/** @brief Render thread, after each Present. Releases let-go windows and installs new ones, also the first windows that the lane left. */
	void FrameTick();
	/** @brief Any thread. How many FrameTicks could show windows so far. */
	std::uint64_t FrameTicks();

	/** @brief Any thread. Requested, and the graph is up. */
	bool Available();

	/** @brief Held by the texture that shows it and by each DCLF import of it. */
	class Window;

	/** @brief The shell that shows a window, which a moved window's copy takes over. */
	struct Shell
	{
		/** @brief Any thread. */
		std::function<bool(const Window& a_window)> shows;
		/** @brief Render thread. Shows a_to if the shell still shows a_from. */
		std::function<bool(const std::shared_ptr<Window>& a_from, const std::shared_ptr<Window>& a_to)> replace;
	};

	/** @brief Any thread. No shell shows a_window from now on. */
	void NoteHidden(const Window& a_window);

	struct LiveWindow
	{
		std::string path;
		std::uint64_t bytes = 0;
		bool shown = false;
		double hiddenSeconds = -1.0;  // since its shell stopped showing it; negative if none has yet
		long holders = 0;             // the shell that shows it, imports, and a move under way
	};
	/** @brief Any thread; the last holder may let a window go on this thread. */
	std::vector<LiveWindow> LiveWindows();

	/** @brief Windows let go that the next FrameTick begins to release. */
	struct Waiting
	{
		std::uint64_t count = 0;
		std::uint64_t bytes = 0;
	};
	Waiting WaitingForRelease();

	/** @brief Lives as long as a_window, as its index does. */
	ID3D11ShaderResourceView* ViewOf(const Window& a_window);
	std::uint32_t IndexOf(const Window& a_window);

	struct Upload
	{
		D3D11_TEXTURE2D_DESC desc{};               // the window's
		std::string path;                          // for names and the owner label
		std::vector<D3D11_SUBRESOURCE_DATA> mips;  // each mip's bytes, only read during the call
		bool first = false;                        // the texture had no window when this one was read
		/**
		* @brief Once the mips are uploaded, on the render thread or, with a_unseen, on a lane. With a_unseen it shows the window only if nothing
		* can have used the texture yet, and otherwise returns false: the render thread shows it.
		*/
		std::function<bool(const std::shared_ptr<Window>& a_window, bool a_unseen)> install;
		Shell shell;
	};

	/**
	* @brief On a window build's thread, while Available. Makes the window and queues it for the next FrameTick.
	* @return Done once installed. Null when no window could be made, with a_why; a_why stays empty while the game exits.
	* Throws when the graph has no room for the window.
	*/
	std::shared_ptr<PendingWindow> Queue(Upload a_upload, std::string& a_why);

	struct Counters
	{
		std::uint64_t made = 0;
		std::uint64_t madeOnLane = 0;  // first windows the lane showed
		std::uint64_t installFrames = 0;
		std::uint64_t installMicroseconds = 0;  // FrameTick's time on the frames that installed windows
		std::uint64_t installMaxMicroseconds = 0;
		std::uint64_t movesPrepared = 0;
		std::uint64_t movesShown = 0;
		std::uint64_t movesUnshown = 0;  // windows the mover chose that no shell shows
		std::uint64_t movedBytes = 0;
	};
	Counters GetCounters();
}
