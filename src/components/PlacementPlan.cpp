/*
MoLLi's Placement Plan, as the Leveled List Viewer reads it.
*/

#include "PlacementPlan.h"

#include "../../lib/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>

namespace placement {

namespace {

using json = nlohmann::json;

// Files in placements/ that aren't a plugin's plan.
constexpr std::array<const char*, 3> kReservedFiles = {"npcs.json", "lock.json", "rejected.json"};

// A text field; missing and null read as empty.
std::string Text(const json& object, const char* key) {
	auto it = object.find(key);
	if (it == object.end() || it->is_null())
		return {};
	return it->get<std::string>();
}

std::vector<std::string> Texts(const json& object, const char* key) {
	auto it = object.find(key);
	if (it == object.end() || it->is_null())
		return {};
	return it->get<std::vector<std::string>>();
}

// A FormID written as hex text ("10CFB6").
uint32_t HexId(const json& object, const char* key) {
	return static_cast<uint32_t>(std::stoul(object.at(key).get<std::string>(), nullptr, 16));
}

RecordRef ReadRecordRef(const json& object) {
	return {Text(object, "editor_id"), Text(object, "plugin"), HexId(object, "form_id")};
}

Part ReadPart(const json& object) {
	Part part;
	part.editorId = Text(object, "editor_id");
	part.plugin = Text(object, "plugin");
	part.formId = HexId(object, "form_id");
	part.slots = object.at("slots").get<std::vector<int>>();
	part.fromPlugin = Text(object, "from_plugin");
	part.patchedAs = Text(object, "patched_as");
	return part;
}

SublistPosition ReadSublistPosition(const json& object) {
	SublistPosition sublist;
	sublist.list = Text(object, "list");
	sublist.position = object.at("position").get<int>();
	if (const auto& level = object.at("level"); !level.is_null())
		sublist.level = level.get<int>();
	sublist.school = Text(object, "school");
	if (auto it = object.find("vanilla_item"); it != object.end() && !it->is_null())
		sublist.vanillaItem = ReadRecordRef(*it);
	return sublist;
}

Outfit ReadOutfit(const json& object) {
	Outfit outfit;
	outfit.name = Text(object, "name");
	outfit.outfitGroup = Text(object, "outfit_group");
	outfit.armorType = Text(object, "armor_type");
	for (const auto& part : object.at("parts"))
		outfit.parts.push_back(ReadPart(part));
	outfit.level = object.at("level").get<int>();
	if (const auto& tier = object.at("tier"); !tier.is_null())
		outfit.tier = tier.get<int>();
	outfit.clothingGroup = Text(object, "clothing_group");
	outfit.school = Text(object, "school");
	for (const auto& sublist : object.at("enchantment_sublists"))
		outfit.enchantmentSublists.push_back(ReadSublistPosition(sublist));
	outfit.leveledLists = Texts(object, "leveled_lists");
	outfit.generatedLists = Texts(object, "generated_lists");
	outfit.outfitRecord = Text(object, "outfit_record");
	outfit.why = Texts(object, "why");
	return outfit;
}

SkippedPart ReadSkippedPart(const json& object) {
	return {Text(object, "editor_id"), Text(object, "plugin"), HexId(object, "form_id"), Text(object, "reason"),
			Text(object, "from_plugin")};
}

PluginPlan ReadPluginPlan(const json& document) {
	PluginPlan plan;
	plan.plugin = Text(document, "plugin");
	plan.status = Text(document, "status");
	plan.skipReason = Text(document, "skip_reason");
	plan.consolidatedInto = Text(document, "consolidated_into");
	for (const auto& outfit : document.at("outfits"))
		plan.outfits.push_back(ReadOutfit(outfit));
	if (auto it = document.find("skipped_parts"); it != document.end())
		for (const auto& part : *it)
			plan.skippedParts.push_back(ReadSkippedPart(part));
	return plan;
}

std::string Lower(std::string text) {
	std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return text;
}

} // namespace

Plan LoadPlan(const std::filesystem::path& dir) {
	Plan plan;
	std::error_code error;
	if (!std::filesystem::is_directory(dir, error)) {
		plan.errors.push_back("Placement Plan folder " + dir.string() + " doesn't exist");
		return plan;
	}

	for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
		const std::string name = entry.path().filename().string();
		if (!entry.is_regular_file() || entry.path().extension() != ".json")
			continue;
		if (std::find(kReservedFiles.begin(), kReservedFiles.end(), name) != kReservedFiles.end())
			continue;
		try {
			std::ifstream file(entry.path());
			const json document = json::parse(file);
			const int version = document.at("plan_version").get<int>();
			if (version != kPlanVersion) {
				plan.errors.push_back(name + ": plan_version " + std::to_string(version) + ", this viewer reads " +
									  std::to_string(kPlanVersion) + " (update MoLLi or the viewer)");
				continue;
			}
			plan.plugins.push_back(ReadPluginPlan(document));
		}
		catch (const std::exception& e) {
			plan.errors.push_back(name + ": " + e.what());
		}
	}
	if (error)
		plan.errors.push_back("Placement Plan folder " + dir.string() + ": " + error.message());

	std::sort(plan.plugins.begin(), plan.plugins.end(),
			  [](const PluginPlan& a, const PluginPlan& b) { return Lower(a.plugin) < Lower(b.plugin); });
	return plan;
}

} // namespace placement
