/*
MoLLi's Placement Plan, as the Leveled List Viewer reads it: where every
Outfit of a plugin goes and why. MoLLi (modular-leveled-lists) writes one JSON
file per plugin into its placements/ folder; see docs/leveled-list-viewer.md.
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace placement {

/// Version of the plan's JSON layout this viewer reads (MoLLi's PLAN_VERSION).
constexpr int kPlanVersion = 2;

/// A record as the game identifies it: the plugin that defines it and its local id.
struct RecordRef {
	std::string editorId;
	std::string plugin;
	uint32_t formId = 0; // low 24 bits
};

/// One Part of an Outfit.
struct Part {
	std::string editorId;
	std::string plugin; // the plugin that defines the record
	uint32_t formId = 0;
	std::vector<int> slots;
	std::string fromPlugin; // the consolidated client it comes from; empty for the plugin's own
	std::string patchedAs;	// EditorID of MoLLi's patched copy; empty if none
};

/// One position an Outfit holds in an Enchantment Sublist.
struct SublistPosition {
	std::string list;
	int position = 0;
	std::optional<int> level;
	std::string school; // empty when the vanilla item's enchantment is no school
	std::optional<RecordRef> vanillaItem;
};

/// Where one Outfit goes and which settings or rules decided it.
struct Outfit {
	std::string name;
	std::string outfitGroup; // "Armor Outfit", "Robe Outfit" or "Civilian Outfit"
	std::string armorType;
	std::vector<Part> parts;
	int level = 0;
	std::optional<int> tier;   // armor Outfits only
	std::string clothingGroup; // clothing path only
	std::string school;		   // clothing path only
	std::vector<SublistPosition> enchantmentSublists;
	std::vector<std::string> leveledLists;
	std::vector<std::string> generatedLists;
	std::string outfitRecord;
	std::vector<std::string> why;
};

/// A Part that went into no Outfit, and why.
struct SkippedPart {
	std::string editorId;
	std::string plugin;
	uint32_t formId = 0;
	std::string reason;
	std::string fromPlugin;
};

/// What MoLLi does with a plugin.
enum class PluginStatus {
	Placed,		  // its Outfits are placed
	Consolidated, // its Parts are placed with another plugin's (consolidatedInto)
	Skipped,	  // nothing of it is placed (skipReason)
};

/// One plugin's plan: its Outfits, or why it has none.
struct PluginPlan {
	std::string plugin;
	PluginStatus status = PluginStatus::Placed;
	std::string skipReason; // may also be set for a placed plugin: why another shard skipped it
	std::string consolidatedInto;
	std::vector<Outfit> outfits;
	std::vector<SkippedPart> skippedParts;
};

struct Plan {
	std::vector<PluginPlan> plugins; // sorted by plugin name, case-insensitively
	std::vector<std::string> errors; // one per file (or folder) that couldn't be read
};

/// A record as the plan's readers name it: "EditorID (013911~Skyrim.esm)".
std::string RecordText(const std::string& editorId, const std::string& plugin, uint32_t formId);

/// Read every plugin plan (<plugin>.json) of a placements/ folder. Files that
/// can't be read (broken JSON, another plan_version, an unknown status) are
/// left out and named in Plan::errors; so is a folder that doesn't exist.
Plan LoadPlan(const std::filesystem::path& dir);

} // namespace placement
