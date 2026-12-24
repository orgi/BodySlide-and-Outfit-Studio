// Tests for the order of the Placement Plan's plugins and the steps through their Outfits.

#include "../lib/doctest/doctest.h"

#include "../src/components/PlanOrder.h"

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using placement::PluginOrder;

namespace {

// A Data folder and a Limo staging folder under the system temp folder, removed afterwards.
struct LimoDirs {
	fs::path root;
	fs::path data;
	fs::path staging;
	explicit LimoDirs(const std::string& name)
		: root(fs::temp_directory_path() / ("llv-order-tests-" + name))
		, data(root / "Data")
		, staging(root / "staging") {
		fs::remove_all(root);
		fs::create_directories(data);
		fs::create_directories(staging);
	}
	~LimoDirs() { fs::remove_all(root); }
	void Deployed(const std::string& text) const { std::ofstream(data / ".lmmfiles") << text; }
	void Mods(const std::string& text) const { std::ofstream(staging / "lmm_mods.json") << text; }
};

std::vector<std::string> Sorted(std::vector<placement::ListedPlugin> plugins, PluginOrder order) {
	placement::SortPlugins(plugins, order);
	std::vector<std::string> names;
	for (const auto& plugin : plugins)
		names.push_back(plugin.name);
	return names;
}

using Names = std::vector<std::string>;

} // namespace

TEST_CASE("a plugin has the installation date of the mod it was deployed from") {
	LimoDirs dirs("dates");
	dirs.Deployed(R"json({"files": [
		{"path": "Update.esm", "mod_id": 3},
		{"path": "meshes/armor/boots.nif", "mod_id": 3},
		{"path": "Dawnguard.esm", "mod_id": 7}]})json");
	dirs.Mods(R"json({"name": "Game", "installed_mods": [
		{"id": 3, "name": "First", "install_time": 1700000000},
		{"id": 7, "name": "Second", "install_time": 1800000000}]})json");

	const placement::InstallDates dates = placement::LoadInstallDates(dirs.data, dirs.staging);

	CHECK(dates.errors.empty());
	CHECK(dates.byPlugin.size() == 2);
	CHECK(dates.Of("Update.esm") == 1700000000);
	CHECK(dates.Of("DAWNGUARD.esm") == 1800000000);
	CHECK_FALSE(dates.Of("Skyrim.esm").has_value());
}

TEST_CASE("a plugin of a mod Limo doesn't list is reported") {
	LimoDirs dirs("unknown-mod");
	dirs.Deployed(R"json({"files": [{"path": "Update.esm", "mod_id": 3}]})json");
	dirs.Mods(R"json({"installed_mods": []})json");

	const placement::InstallDates dates = placement::LoadInstallDates(dirs.data, dirs.staging);

	CHECK(dates.byPlugin.empty());
	REQUIRE(dates.errors.size() == 1);
	CHECK(dates.errors[0].find("update.esm") != std::string::npos);
}

TEST_CASE("missing or broken Limo files are reported with their name") {
	LimoDirs dirs("broken");
	placement::InstallDates dates = placement::LoadInstallDates(dirs.data, dirs.staging);
	REQUIRE(dates.errors.size() == 1);
	CHECK(dates.errors[0].find("lmm_mods.json") != std::string::npos);

	dirs.Mods(R"json({"installed_mods": []})json");
	dirs.Deployed("{broken");
	dates = placement::LoadInstallDates(dirs.data, dirs.staging);
	REQUIRE(dates.errors.size() == 1);
	CHECK(dates.errors[0].find(".lmmfiles") != std::string::npos);
}

TEST_CASE("the plugins by name, installation date and number of Outfits") {
	const std::vector<placement::ListedPlugin> plugins = {
		{0, "delta", 2, 300},
		{1, "Alpha", 5, std::nullopt},
		{2, "charlie", 2, 100},
		{3, "Bravo", 9, 300},
	};

	CHECK(Sorted(plugins, PluginOrder::Name) == Names{"Alpha", "Bravo", "charlie", "delta"});
	// The newest first, the same date by name, no date last
	CHECK(Sorted(plugins, PluginOrder::Installed) == Names{"Bravo", "delta", "charlie", "Alpha"});
	// The most first, the same number by name
	CHECK(Sorted(plugins, PluginOrder::Outfits) == Names{"Bravo", "Alpha", "charlie", "delta"});
}

TEST_CASE("stepping from an Outfit goes to its neighbours and around at the ends") {
	CHECK(placement::StepOutfit(3, 0, true, true) == 1u);
	CHECK(placement::StepOutfit(3, 2, true, true) == 0u);
	CHECK(placement::StepOutfit(3, 2, true, false) == 1u);
	CHECK(placement::StepOutfit(3, 0, true, false) == 2u);
}

TEST_CASE("stepping from a plugin goes to its first Outfit or the one before it") {
	CHECK(placement::StepOutfit(3, 1, false, true) == 1u);
	CHECK(placement::StepOutfit(3, 1, false, false) == 0u);
	// Below the last Outfit and above the first
	CHECK(placement::StepOutfit(3, 3, false, true) == 0u);
	CHECK(placement::StepOutfit(3, 0, false, false) == 2u);
}

TEST_CASE("there is no step without Outfits") {
	CHECK_FALSE(placement::StepOutfit(0, 0, false, true).has_value());
	CHECK_FALSE(placement::StepOutfit(0, 0, false, false).has_value());
}
