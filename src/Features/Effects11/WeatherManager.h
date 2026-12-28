#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class WeatherManager
{
public:
	static WeatherManager& GetSingleton();

	struct WeatherEntry
	{
		std::string fileName;  ///< below the preset's folder (PresetPath::NameInside)
		std::vector<uint32_t> weatherIDs;
	};

	void Initialize();
	void LoadWeatherList();
	void LoadLocationWeather();

	/** @brief Looks up a listed weather independently of EnableMultipleWeathers. Render side; valid until the next Initialize. */
	const WeatherEntry* FindWeatherEntry(uint32_t weatherID) const;

	/** @brief Any thread. Whether two weathers use one listed entry, or neither is listed. */
	bool ShareWeatherEntry(uint32_t a_first, uint32_t a_second) const;

	/// @brief Gets the effective weather ID, checking for location-based overrides first.
	/// @param actualWeatherID The real weather form ID from the game
	/// @return Location-mapped weather ID if applicable, otherwise the actual weather ID
	uint32_t GetEffectiveWeatherID(uint32_t actualWeatherID);

	/// @brief Gets the ENB SDK weather index of a weather ID: N for its [WEATHERnnn] section.
	/// @return 0 when the weather is not listed or EnableMultipleWeathers is off ("weather not captured")
	uint32_t GetWeatherIndex(uint32_t weatherID) const;

	/** @brief Render side; valid until the next Initialize. */
	const std::unordered_map<std::string, WeatherEntry>& GetWeatherEntries() const { return weatherList.load(std::memory_order_acquire)->entries; }

	std::unordered_map<std::string, std::string> GetWeatherFiles() const;

	/** @brief Drops the load-order index; ENB weather list and location keys are matched without it. */
	static constexpr uint32_t LocalFormIDMask = 0x00FFFFFF;

private:
	// The listed weathers by section, and each weather's section. The editor's reload (render side) replaces the list whole while the
	// game thread's sky update reads it.
	struct WeatherList
	{
		std::unordered_map<std::string, WeatherEntry> entries;
		std::unordered_map<uint32_t, std::string> sections;
	};
	std::atomic<std::shared_ptr<const WeatherList>> weatherList{ std::make_shared<const WeatherList>() };
	WeatherList ReadWeatherList();

	// Worldspace ID -> location ID -> fake weather ID. The editor's reload (render side) replaces it whole while the game thread's
	// capture reads it.
	using LocationWeatherMap = std::unordered_map<uint32_t, std::unordered_map<uint32_t, uint32_t>>;
	std::atomic<std::shared_ptr<const LocationWeatherMap>> locationWeatherMap;

	void ParseWeatherIDs(const std::string& weatherIDsStr, std::vector<uint32_t>& weatherIDs);
	uint32_t ParseHexID(const std::string& hexStr);
};