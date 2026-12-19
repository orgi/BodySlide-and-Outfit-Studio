/*
A Placement Plan Outfit as the Leveled List Viewer renders it.
*/

#include "PlanOutfit.h"

#include <algorithm>
#include <cctype>

namespace placement {

namespace {

// Plugin names are compared as the game compares them: in any case.
bool SamePlugin(const std::string& a, const std::string& b) {
	return a.size() == b.size() &&
		   std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

} // namespace

std::string SlotsLabel(const std::vector<int>& slots) {
	std::string label = "Slots";
	for (size_t i = 0; i < slots.size(); ++i)
		label += (i == 0 ? " " : ", ") + std::to_string(slots[i]);
	return label;
}

lldata::OutfitEntry BuildOutfitEntry(const std::string& plugin, const Outfit& outfit, const PartPieces& piecesForPart,
									 int& groupCounter) {
	lldata::OutfitEntry entry;
	entry.name = outfit.name;
	entry.editorId = outfit.outfitRecord;
	entry.sourcePlugin = plugin;
	entry.minLevel = static_cast<uint16_t>(std::max(1, outfit.level));

	// Parts by their Slots, in plan order: Parts that share a Slot, directly or
	// through another Part, are one choice (one of them can be worn at a time).
	std::vector<std::pair<std::vector<int>, std::vector<const Part*>>> bySlots;
	auto shares = [](const std::vector<int>& a, const std::vector<int>& b) {
		return std::any_of(a.begin(), a.end(), [&](int slot) { return std::find(b.begin(), b.end(), slot) != b.end(); });
	};
	for (const Part& part : outfit.parts) {
		std::vector<size_t> sharing;
		for (size_t g = 0; g < bySlots.size(); ++g)
			if (shares(part.slots, bySlots[g].first))
				sharing.push_back(g);
		if (sharing.empty()) {
			std::vector<int> slots = part.slots;
			std::sort(slots.begin(), slots.end());
			bySlots.push_back({slots, {&part}});
			continue;
		}
		// The Part joins the first of the groups it shares Slots with; the others merge into it.
		auto& [slots, parts] = bySlots[sharing.front()];
		for (auto g = sharing.rbegin(); g + 1 != sharing.rend(); ++g) {
			slots.insert(slots.end(), bySlots[*g].first.begin(), bySlots[*g].first.end());
			parts.insert(parts.end(), bySlots[*g].second.begin(), bySlots[*g].second.end());
			bySlots.erase(bySlots.begin() + *g);
		}
		slots.insert(slots.end(), part.slots.begin(), part.slots.end());
		parts.push_back(&part);
		std::sort(slots.begin(), slots.end());
		slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
		std::sort(parts.begin(), parts.end()); // plan order: the Parts are elements of outfit.parts
	}

	std::string missing;
	for (const auto& [slots, parts] : bySlots) {
		lldata::OutfitGroupInfo group;
		if (parts.size() > 1) {
			group.groupId = groupCounter++;
			group.label = SlotsLabel(slots);
			entry.useAnyGroupNames[group.groupId] = group.label;
		}
		for (size_t i = 0; i < parts.size(); ++i) {
			const Part& part = *parts[i];
			std::optional<std::vector<lldata::OutfitPiece>> pieces = piecesForPart(part);
			const bool resolved = pieces.has_value();
			std::string diagnostic;
			if (!resolved) {
				diagnostic = RecordText(part.editorId, part.plugin, part.formId);
				missing += (missing.empty() ? "" : "; ") + diagnostic;
				lldata::OutfitPiece stub;
				stub.name = "[" + part.editorId + "]";
				stub.editorId = part.editorId;
				stub.armorType = "Unknown";
				stub.bodySlots = part.slots;
				pieces = std::vector<lldata::OutfitPiece>{stub};
				++entry.unresolvedPieceCount;
			}
			for (auto& piece : *pieces) {
				if (group.groupId >= 0)
					piece.useAnyPath = {{group.groupId, static_cast<int>(i)}};
				if (!piece.nifPath.empty())
					++entry.resolvedPieceCount;
				entry.pieces.push_back(std::move(piece));
			}
			if (group.groupId >= 0) {
				lldata::OutfitVariantInfo variant;
				variant.variantIdx = static_cast<int>(i);
				variant.label = part.editorId;
				variant.resolved = resolved;
				variant.diagnostic = diagnostic;
				group.variants.push_back(std::move(variant));
			}
		}
		if (group.groupId >= 0)
			entry.useAnyGroups.push_back(std::move(group));
	}
	if (!missing.empty())
		entry.loadDiagnostics = "Parts not in the load order: " + missing;
	return entry;
}

ReplacedOutfit FindReplaced(const Outfit& outfit, const VanillaRecords& vanilla) {
	ReplacedOutfit replaced;
	replaced.outfit = outfit;
	replaced.outfit.name = outfit.name + " (vanilla)";
	replaced.outfit.parts.clear();
	auto add = [&](const Part& part) {
		auto& parts = replaced.outfit.parts;
		const bool known = std::any_of(parts.begin(), parts.end(), [&](const Part& p) { return p.formId == part.formId && SamePlugin(p.plugin, part.plugin); });
		if (!known)
			parts.push_back(part);
	};

	for (const SublistPosition& position : outfit.enchantmentSublists) {
		if (!position.vanillaItem) {
			replaced.notes.push_back(position.list + " #" + std::to_string(position.position) + ": no vanilla item");
			continue;
		}
		const RecordRef& item = *position.vanillaItem;
		std::optional<Part> part = vanilla.armo(item);
		if (!part) {
			part = Part();
			part->editorId = item.editorId;
			part->plugin = item.plugin;
			part->formId = item.formId;
		}
		add(*part);
	}
	if (!outfit.enchantmentSublists.empty())
		return replaced;

	for (const std::string& list : outfit.leveledLists) {
		std::optional<std::vector<std::pair<int, Part>>> armors = vanilla.listArmors(list);
		if (!armors) {
			replaced.notes.push_back(list + ": no master file of the game has it");
			continue;
		}
		int level = -1;
		for (const auto& [entryLevel, part] : *armors)
			if (entryLevel <= outfit.level)
				level = std::max(level, entryLevel);
		if (level < 0) {
			replaced.notes.push_back(list + ": nothing up to level " + std::to_string(outfit.level));
			continue;
		}
		std::string note = list + ": level " + std::to_string(level);
		if (level != outfit.level)
			note += " (none at level " + std::to_string(outfit.level) + ")";
		replaced.notes.push_back(note);
		for (const auto& [entryLevel, part] : *armors)
			if (entryLevel == level)
				add(part);
	}
	return replaced;
}

} // namespace placement
