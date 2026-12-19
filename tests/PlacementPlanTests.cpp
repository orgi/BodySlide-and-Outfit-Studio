// Tests for the Leveled List Viewer's reading of MoLLi's Placement Plan.
// Build and run: cmake --build Release --target LeveledListViewerTests && ctest --test-dir Release

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "../lib/doctest/doctest.h"

#include "../src/components/PlacementPlan.h"

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace {

// A fresh, empty folder under the system temp folder, removed afterwards.
struct TempDir {
	fs::path path;
	explicit TempDir(const std::string& name) : path(fs::temp_directory_path() / ("llv-plan-tests-" + name)) {
		fs::remove_all(path);
		fs::create_directories(path);
	}
	~TempDir() { fs::remove_all(path); }
	void Write(const std::string& file, const std::string& text) const { std::ofstream(path / file) << text; }
};

std::string SkippedPlan(const std::string& plugin, const std::string& reason) {
	return R"json({"plan_version": 2, "plugin": ")json" + plugin + R"json(", "status": "skipped", "skip_reason": ")json" + reason +
		   R"json(", "consolidated_into": null, "outfits": [], "skipped_parts": []})json";
}

} // namespace

TEST_CASE("a placed plugin with its Outfits") {
	TempDir dir("placed");
	dir.Write("Knights.esp.json", R"json({
  "plan_version": 2, "plugin": "Knights.esp", "status": "placed",
  "skip_reason": null, "consolidated_into": null,
  "outfits": [{
    "name": "Knight", "outfit_group": "Armor Outfit", "armor_type": "Light Armor",
    "parts": [
      {"editor_id": "KnightCuirass", "plugin": "Knights.esp", "form_id": "000800", "slots": [32],
       "from_plugin": null, "patched_as": null},
      {"editor_id": "KnightBoots", "plugin": "Base.esp", "form_id": "000801", "slots": [37],
       "from_plugin": "Knights_modular.esp", "patched_as": "_molli_KnightBoots"}
    ],
    "level": 8, "tier": 1, "clothing_group": null, "school": null,
    "enchantment_sublists": [{"list": "SublistEnchArmorHideCuirass03", "position": 6, "level": 6,
      "school": "Restoration",
      "vanilla_item": {"editor_id": "EnchArmorHideCuirassRestoration03", "plugin": "Skyrim.esm", "form_id": "10CFB6"}}],
    "leveled_lists": ["LItemArmorCuirassLight"], "generated_lists": ["Knights - Knight [32]"],
    "outfit_record": "Knights - Knight (Light Armor)", "why": ["armor_type Light Armor from settings"]
  }],
  "skipped_parts": [{"editor_id": "KnightCape", "plugin": "Knights.esp", "form_id": "000802",
    "reason": "ignored_armor_parts '.*Cape.*'", "from_plugin": null}]
})json");

	placement::Plan plan = placement::LoadPlan(dir.path);

	CHECK(plan.errors.empty());
	REQUIRE(plan.plugins.size() == 1);
	const placement::PluginPlan& knights = plan.plugins[0];
	CHECK(knights.plugin == "Knights.esp");
	CHECK(knights.status == placement::PluginStatus::Placed);
	REQUIRE(knights.outfits.size() == 1);
	const placement::Outfit& outfit = knights.outfits[0];
	CHECK(outfit.name == "Knight");
	CHECK(outfit.outfitGroup == "Armor Outfit");
	CHECK(outfit.armorType == "Light Armor");
	CHECK(outfit.tier == 1);
	CHECK(outfit.level == 8);
	CHECK(outfit.clothingGroup.empty());
	REQUIRE(outfit.parts.size() == 2);
	CHECK(outfit.parts[0].fromPlugin.empty());
	CHECK(outfit.parts[1].editorId == "KnightBoots");
	CHECK(outfit.parts[1].plugin == "Base.esp");
	CHECK(outfit.parts[1].formId == 0x000801u);
	CHECK(outfit.parts[1].slots == std::vector<int>{37});
	CHECK(outfit.parts[1].fromPlugin == "Knights_modular.esp");
	CHECK(outfit.parts[1].patchedAs == "_molli_KnightBoots");
	REQUIRE(outfit.enchantmentSublists.size() == 1);
	const placement::SublistPosition& sublist = outfit.enchantmentSublists[0];
	CHECK(sublist.list == "SublistEnchArmorHideCuirass03");
	CHECK(sublist.position == 6);
	CHECK(sublist.level == 6);
	CHECK(sublist.school == "Restoration");
	REQUIRE(sublist.vanillaItem.has_value());
	CHECK(sublist.vanillaItem->plugin == "Skyrim.esm");
	CHECK(sublist.vanillaItem->formId == 0x10CFB6u);
	CHECK(outfit.leveledLists == std::vector<std::string>{"LItemArmorCuirassLight"});
	CHECK(outfit.generatedLists == std::vector<std::string>{"Knights - Knight [32]"});
	CHECK(outfit.outfitRecord == "Knights - Knight (Light Armor)");
	CHECK(outfit.why == std::vector<std::string>{"armor_type Light Armor from settings"});
	REQUIRE(knights.skippedParts.size() == 1);
	CHECK(knights.skippedParts[0].editorId == "KnightCape");
	CHECK(knights.skippedParts[0].formId == 0x000802u);
	CHECK(knights.skippedParts[0].reason == "ignored_armor_parts '.*Cape.*'");
}

TEST_CASE("skipped and consolidated plugins, sorted by name") {
	TempDir dir("others");
	dir.Write("broken mod.esp.json", SkippedPlan("broken mod.esp", "not installed"));
	dir.Write("Armor_modular.esp.json", R"json({"plan_version": 2, "plugin": "Armor_modular.esp", "status": "consolidated",
  "skip_reason": null, "consolidated_into": "Armor.esp", "outfits": [], "skipped_parts": []})json");

	placement::Plan plan = placement::LoadPlan(dir.path);

	CHECK(plan.errors.empty());
	REQUIRE(plan.plugins.size() == 2);
	CHECK(plan.plugins[0].plugin == "Armor_modular.esp");
	CHECK(plan.plugins[0].status == placement::PluginStatus::Consolidated);
	CHECK(plan.plugins[0].consolidatedInto == "Armor.esp");
	CHECK(plan.plugins[1].plugin == "broken mod.esp");
	CHECK(plan.plugins[1].status == placement::PluginStatus::Skipped);
	CHECK(plan.plugins[1].skipReason == "not installed");
}

TEST_CASE("files that aren't a plugin's plan are left out") {
	TempDir dir("reserved");
	dir.Write("npcs.json", R"json({"plan_version": 2, "outfit_records": [], "faction_lists": []})json");
	dir.Write("lock.json", "{}");
	dir.Write("rejected.json", R"json({"plan_version": 2, "rejected": []})json");
	dir.Write("notes.txt", "not a plan");
	dir.Write("Knights.esp.json", SkippedPlan("Knights.esp", "not installed"));

	placement::Plan plan = placement::LoadPlan(dir.path);

	CHECK(plan.errors.empty());
	REQUIRE(plan.plugins.size() == 1);
	CHECK(plan.plugins[0].plugin == "Knights.esp");
}

TEST_CASE("a plan of another version is reported, not read") {
	TempDir dir("version");
	dir.Write("Old.esp.json", R"json({"plan_version": 1, "plugin": "Old.esp", "status": "placed", "outfits": []})json");

	placement::Plan plan = placement::LoadPlan(dir.path);

	CHECK(plan.plugins.empty());
	REQUIRE(plan.errors.size() == 1);
	CHECK(plan.errors[0].find("Old.esp.json") != std::string::npos);
	CHECK(plan.errors[0].find("plan_version 1") != std::string::npos);
}

TEST_CASE("broken JSON is reported with the file name") {
	TempDir dir("broken");
	dir.Write("Broken.esp.json", "{ not json");
	dir.Write("Knights.esp.json", SkippedPlan("Knights.esp", "not installed"));

	placement::Plan plan = placement::LoadPlan(dir.path);

	REQUIRE(plan.plugins.size() == 1);
	REQUIRE(plan.errors.size() == 1);
	CHECK(plan.errors[0].find("Broken.esp.json") != std::string::npos);
}

TEST_CASE("a missing folder is reported") {
	placement::Plan plan = placement::LoadPlan(fs::temp_directory_path() / "llv-plan-tests-does-not-exist");

	CHECK(plan.plugins.empty());
	REQUIRE(plan.errors.size() == 1);
	CHECK(plan.errors[0].find("llv-plan-tests-does-not-exist") != std::string::npos);
}

TEST_CASE("a plan with a status this viewer doesn't know is reported, not read") {
	TempDir dir("status");
	dir.Write("Odd.esp.json", R"json({"plan_version": 2, "plugin": "Odd.esp", "status": "postponed",
  "skip_reason": null, "consolidated_into": null, "outfits": [], "skipped_parts": []})json");

	placement::Plan plan = placement::LoadPlan(dir.path);

	CHECK(plan.plugins.empty());
	REQUIRE(plan.errors.size() == 1);
	CHECK(plan.errors[0].find("Odd.esp.json") != std::string::npos);
	CHECK(plan.errors[0].find("postponed") != std::string::npos);
}

TEST_CASE("a Sublist position may have no level") {
	TempDir dir("sublist-level");
	dir.Write("Robes.esp.json", R"json({"plan_version": 2, "plugin": "Robes.esp", "status": "placed",
  "skip_reason": null, "consolidated_into": null, "skipped_parts": [],
  "outfits": [{"name": "Robe", "outfit_group": "Robe Outfit", "armor_type": "Clothing", "parts": [],
    "level": 1, "tier": null, "clothing_group": null, "school": null,
    "enchantment_sublists": [{"list": "SublistEnchRobes", "position": 2, "level": null, "school": "",
      "vanilla_item": null}],
    "leveled_lists": [], "generated_lists": [], "outfit_record": null, "why": []}]})json");

	placement::Plan plan = placement::LoadPlan(dir.path);

	CHECK(plan.errors.empty());
	REQUIRE(plan.plugins.size() == 1);
	REQUIRE(plan.plugins[0].outfits.size() == 1);
	const placement::Outfit& outfit = plan.plugins[0].outfits[0];
	CHECK_FALSE(outfit.tier.has_value());
	REQUIRE(outfit.enchantmentSublists.size() == 1);
	CHECK_FALSE(outfit.enchantmentSublists[0].level.has_value());
	CHECK_FALSE(outfit.enchantmentSublists[0].vanillaItem.has_value());
}
