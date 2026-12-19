/*
A Placement Plan Outfit as the Leveled List Viewer renders it.
*/

#pragma once

#include "LeveledListData.h"
#include "PlacementPlan.h"

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace placement {

/// The pieces of one Part, as LeveledListData builds them from the Part's
/// cached ARMO; nullopt when the Part's record isn't in the load order.
using PartPieces = std::function<std::optional<std::vector<lldata::OutfitPiece>>(const Part&)>;

/// "Slots 32, 37"
std::string SlotsLabel(const std::vector<int>& slots);

/// The Outfit of plugin ``plugin`` as the previewer shows it. Parts with the
/// same Slots are variants of one "Use Any" choice (group ids taken from
/// ``groupCounter``; the first variant is shown); other Parts are always
/// shown. A Part missing from the load order becomes a stub piece and is
/// named in OutfitEntry::loadDiagnostics.
lldata::OutfitEntry BuildOutfitEntry(const std::string& plugin, const Outfit& outfit, const PartPieces& piecesForPart,
									 int& groupCounter);

/// Where the vanilla records an Outfit takes the place of are found.
struct VanillaRecords {
	/// The ARMO a plan record names, as a Part with its Slots; nullopt when it isn't in the load order.
	std::function<std::optional<Part>(const RecordRef&)> armo;
	/// The ARMOs of a leveled list as the game's master files leave it (before
	/// any other plugin's override), each with the level of its entry, nested
	/// lists expanded; nullopt when no master file has a list with this EditorID.
	std::function<std::optional<std::vector<std::pair<int, Part>>>(const std::string& list)> listArmors;
};

/// What an Outfit takes the place of.
struct ReplacedOutfit {
	Outfit outfit;					// the Outfit with the vanilla items as its Parts
	std::vector<std::string> notes; // where the items come from, per leveled list
};

/// The vanilla items an Outfit takes the place of: the vanilla items of its
/// Enchantment Sublist positions, else the entries of its leveled lists at its
/// Level (at the highest level below it when a list has none at its Level).
/// Each item is one Part, however often it is replaced.
ReplacedOutfit FindReplaced(const Outfit& outfit, const VanillaRecords& vanilla);

} // namespace placement
