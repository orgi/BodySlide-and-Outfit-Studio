/*
A Placement Plan Outfit as the Leveled List Viewer renders it.
*/

#pragma once

#include "LeveledListData.h"
#include "PlacementPlan.h"

#include <functional>
#include <optional>
#include <vector>

namespace placement {

/// The pieces of one Part, as LeveledListData builds them from the Part's
/// cached ARMO; nullopt when the Part's record isn't in the load order.
using PartPieces = std::function<std::optional<std::vector<lldata::OutfitPiece>>(const Part&)>;

/// The Outfit of plugin ``plugin`` as the previewer shows it. Parts with the
/// same Slots are variants of one "Use Any" choice (group ids taken from
/// ``groupCounter``; the first variant is shown); other Parts are always
/// shown. A Part missing from the load order becomes a stub piece and is
/// named in OutfitEntry::loadDiagnostics.
lldata::OutfitEntry BuildOutfitEntry(const std::string& plugin, const Outfit& outfit, const PartPieces& piecesForPart,
									 int& groupCounter);

} // namespace placement
