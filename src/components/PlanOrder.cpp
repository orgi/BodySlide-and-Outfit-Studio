/*
The order in which the Leveled List Viewer lists a Placement Plan's plugins,
and the steps from Outfit to Outfit through that list.
*/

#include "PlanOrder.h"

#include "../../lib/nlohmann/json.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <stdexcept>

namespace placement {

namespace {

using json = nlohmann::json;

std::string Lower(std::string text) {
	std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return text;
}

bool IsPlugin(const std::string& lowerPath) {
	if (lowerPath.size() < 4 || lowerPath.find_first_of("/\\") != std::string::npos)
		return false;
	const std::string extension = lowerPath.substr(lowerPath.size() - 4);
	return extension == ".esp" || extension == ".esm" || extension == ".esl";
}

json ReadJson(const std::filesystem::path& path) {
	std::ifstream file(path);
	if (!file)
		throw std::runtime_error("can't be opened");
	return json::parse(file);
}

} // namespace

std::optional<std::int64_t> InstallDates::Of(const std::string& plugin) const {
	auto it = byPlugin.find(Lower(plugin));
	return it != byPlugin.end() ? std::optional<std::int64_t>(it->second) : std::nullopt;
}

InstallDates LoadInstallDates(const std::filesystem::path& dataDir, const std::filesystem::path& stagingDir) {
	InstallDates dates;

	std::unordered_map<int, std::int64_t> timeOfMod;
	const std::filesystem::path modsFile = stagingDir / "lmm_mods.json";
	try {
		const json document = ReadJson(modsFile);
		for (const auto& mod : document.at("installed_mods"))
			timeOfMod[mod.at("id").get<int>()] = mod.at("install_time").get<std::int64_t>();
	}
	catch (const std::exception& e) {
		dates.errors.push_back(modsFile.u8string() + ": " + e.what());
		return dates;
	}

	const std::filesystem::path deployedFile = dataDir / ".lmmfiles";
	try {
		const json document = ReadJson(deployedFile);
		for (const auto& file : document.at("files")) {
			const std::string name = Lower(file.at("path").get<std::string>());
			if (!IsPlugin(name))
				continue;
			const int mod = file.at("mod_id").get<int>();
			auto time = timeOfMod.find(mod);
			if (time != timeOfMod.end())
				dates.byPlugin[name] = time->second;
			else
				dates.errors.push_back(name + ": its mod " + std::to_string(mod) + " isn't in " + modsFile.u8string());
		}
	}
	catch (const std::exception& e) {
		dates.errors.push_back(deployedFile.u8string() + ": " + e.what());
	}
	return dates;
}

void SortPlugins(std::vector<ListedPlugin>& plugins, PluginOrder order) {
	std::sort(plugins.begin(), plugins.end(), [order](const ListedPlugin& a, const ListedPlugin& b) {
		// An empty date is less than any date.
		if (order == PluginOrder::Installed && a.installed != b.installed)
			return a.installed > b.installed;
		if (order == PluginOrder::Outfits && a.outfits != b.outfits)
			return a.outfits > b.outfits;
		return Lower(a.name) < Lower(b.name);
	});
}

std::optional<std::size_t> StepOutfit(std::size_t count, std::size_t above, bool onOutfit, bool forward) {
	if (count == 0)
		return std::nullopt;
	if (forward)
		return (above + (onOutfit ? 1 : 0)) % count;
	return (above + count - 1) % count;
}

} // namespace placement
