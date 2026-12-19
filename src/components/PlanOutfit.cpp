/*
A Placement Plan Outfit as the Leveled List Viewer renders it.
*/

#include "PlanOutfit.h"

#include <algorithm>
#include <cstdio>

namespace placement {

namespace {

std::string Hex6(uint32_t formId) {
	char buf[8];
	std::snprintf(buf, sizeof(buf), "%06X", static_cast<unsigned>(formId & 0x00FFFFFFu));
	return buf;
}

std::string SlotsLabel(const std::vector<int>& slots) {
	std::string label = "Slots";
	for (size_t i = 0; i < slots.size(); ++i)
		label += (i == 0 ? " " : ", ") + std::to_string(slots[i]);
	return label;
}

} // namespace

lldata::OutfitEntry BuildOutfitEntry(const std::string& plugin, const Outfit& outfit, const PartPieces& piecesForPart,
									 int& groupCounter) {
	lldata::OutfitEntry entry;
	entry.name = outfit.name;
	entry.editorId = outfit.outfitRecord;
	entry.sourcePlugin = plugin;
	entry.minLevel = static_cast<uint16_t>(std::max(1, outfit.level));

	// Parts by their Slots, in plan order: Parts with the same Slots are one choice.
	std::vector<std::pair<std::vector<int>, std::vector<const Part*>>> bySlots;
	for (const Part& part : outfit.parts) {
		std::vector<int> slots = part.slots;
		std::sort(slots.begin(), slots.end());
		auto it = std::find_if(bySlots.begin(), bySlots.end(), [&](const auto& group) { return group.first == slots; });
		if (it == bySlots.end())
			bySlots.push_back({slots, {&part}});
		else
			it->second.push_back(&part);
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
				diagnostic = part.editorId + " (" + Hex6(part.formId) + "~" + part.plugin + ")";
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

} // namespace placement
