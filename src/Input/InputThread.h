#pragma once

#include <cstdint>

/**
 * @brief One thread reads the mouse and the gamepad at the devices' own rate and publishes running totals that any thread reads without blocking.
 *
 * The mouse comes from Raw Input on a message-only window. DirectInput's mouse registers Raw Input for itself when it is acquired, and a process
 * has one Raw Input target per device class, so the game never acquires the mouse and its read is served from these totals (InputTap). When another
 * registrant keeps taking the mouse, the registration fails, or the setting asks for it, the thread reads the DirectInput mouse at 1 kHz instead.
 *
 * The thread also confines the cursor to the game's window while that has the focus and hides the cursor, as DirectInput's exclusive mode did. The
 * game's menus draw a cursor from the mouse counts, so a Windows cursor outside the window would show as a second one.
 */
namespace Input::Thread
{
	enum class Source : std::uint8_t
	{
		None,  // the thread is not running
		RawInput,
		DirectInput,  // the game's DirectInput mouse, read at 1 kHz: the fallback, or the setting
	};

	/** @brief The published state. Totals only grow, so readers take differences. The mouse counts only while this process has the foreground. */
	struct Sample
	{
		std::int64_t x = 0, y = 0;                          // mouse counts, x right and y down
		std::int64_t wheel = 0;                             // wheel, in DirectInput's units (120 a notch), up positive
		double stickX = 0.0, stickY = 0.0;                  // the right stick now, -1 to 1, y up
		double stickIntegralX = 0.0, stickIntegralY = 0.0;  // the right stick's integral over time (stick-seconds)
		std::int64_t time = 0;                              // QueryPerformanceCounter at the publication
		std::uint8_t buttons = 0;                           // those down: bit 0 left, 1 right, 2 middle, 3 and 4 the side buttons
		bool foreground = false;                            // a window of this process is in the foreground
		bool padConnected = false;
		Source source = Source::None;
	};

	/** @brief Once, at load. */
	void Start();

	/** @brief Any thread. */
	bool Running();

	/** @brief The newest published state. Any thread. */
	Sample Read();

	/** @brief The right stick's integral at the QPC time a_time, with a_sample's stick value held until then. */
	void StickIntegralAt(const Sample& a_sample, std::int64_t a_time, double& a_x, double& a_y);

	/** @brief The source the user picked: Raw Input, or DirectInput. Call from the game's poll, after ServeMouseDevice. */
	void SetRawInput(bool a_rawInput);

	/**
	 * @brief The game's DirectInput mouse, at each of its polls, for the fallback.
	 *
	 * The poll makes every Acquire, Unacquire and Release, and the thread only reads: DirectInput hands the acquires of all devices to one hook thread
	 * and can lose the answer when two threads acquire at once, and the engine acquires its keyboard in the poll. The thread has its own reference to
	 * the device, since the engine makes another each time the window is activated.
	 */
	void ServeMouseDevice(void* a_device);

	/** @brief From the game's poll. a_clipAllowed is false while the game shares the mouse with other programs (bBackgroundMouse). */
	void SetGameState(void* a_window, bool a_clipAllowed);

	/** @brief CS's menu shows the Windows cursor, which is confined to the window too. Any thread. */
	void SetMenuCursor(bool a_shown);

	/** @brief Test counts added at the thread's next wake, also without the focus. Any thread. */
	void Inject(std::int32_t a_x, std::int32_t a_y);

	/** @brief Test counts a second, until set to 0. Any thread. */
	void SetInjectRate(double a_x, double a_y);

	/** @brief A test's right stick, read in place of any gamepad from the first call on. Any thread. */
	void SetTestStick(double a_x, double a_y);

	/** @brief For the Debug section. */
	struct Stats
	{
		Source source = Source::None;
		std::uint64_t reports = 0;           // Raw Input mouse reports
		std::uint64_t registrationLost = 0;  // checks that found the registration gone or taken
		std::uint64_t fallbackReads = 0;     // DirectInput reads
		std::uint64_t padPolls = 0;
		std::uint64_t clips = 0, clipReleases = 0;
		bool clipped = false;
		bool padConnected = false;
		bool bySetting = false;  // DirectInput because the setting asks for it, not the fallback
	};
	Stats GetStats();
}
