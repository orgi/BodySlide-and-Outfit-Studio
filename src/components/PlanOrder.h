/*
The order in which the Leveled List Viewer lists a Placement Plan's plugins,
and the steps from Outfit to Outfit through that list.
*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace placement {

/// When the plugins' mods were installed, as the mod manager Limo records it.
struct InstallDates {
	std::unordered_map<std::string, std::int64_t> byPlugin; // file name in lower case → seconds since the epoch
	std::vector<std::string> errors;						// what couldn't be read

	/// The plugin's date, whatever the case of its name; nullopt if Limo has none.
	std::optional<std::int64_t> Of(const std::string& plugin) const;
};

/// Read the installation dates of the plugins Limo deployed to ``dataDir``:
/// its .lmmfiles there names the mod of each file, lmm_mods.json in Limo's
/// ``stagingDir`` the time each mod was installed.
InstallDates LoadInstallDates(const std::filesystem::path& dataDir, const std::filesystem::path& stagingDir);

/// The order of the plugins; the values are saved in the viewer's settings.
enum class PluginOrder {
	Name = 0,
	Installed = 1, // the newest first, plugins without a date last
	Outfits = 2,   // the most Outfits first
};

/// A plugin as the tree lists it.
struct ListedPlugin {
	std::size_t index = 0; // in Plan::plugins
	std::string name;
	std::size_t outfits = 0; // the Outfits listed below it
	std::optional<std::int64_t> installed;
};

/// Sort the plugins; equal ones by name, case-insensitively.
void SortPlugins(std::vector<ListedPlugin>& plugins, PluginOrder order);

/// The next (or previous) one of ``count`` listed Outfits, going around at the
/// ends; nullopt when none is listed. ``above``: the Outfits above the
/// selection. ``onOutfit``: the selection is an Outfit itself, not a plugin.
std::optional<std::size_t> StepOutfit(std::size_t count, std::size_t above, bool onOutfit, bool forward);

} // namespace placement
