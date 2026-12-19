// Tests for turning a Placement Plan Outfit into the OutfitEntry the previewer renders.

#include "../lib/doctest/doctest.h"

#include "../src/components/PlanOutfit.h"

#include <algorithm>

namespace {

placement::Part MakePart(const std::string& editorId, std::vector<int> slots) {
	placement::Part part;
	part.editorId = editorId;
	part.plugin = "Knights.esp";
	part.slots = std::move(slots);
	return part;
}

// Every Part has one piece named after it, except the ones listed as missing.
placement::PartPieces FakePieces(std::vector<std::string> missing = {}, int piecesPerPart = 1) {
	return [missing, piecesPerPart](const placement::Part& part) -> std::optional<std::vector<lldata::OutfitPiece>> {
		if (std::find(missing.begin(), missing.end(), part.editorId) != missing.end())
			return std::nullopt;
		std::vector<lldata::OutfitPiece> pieces(piecesPerPart);
		for (auto& piece : pieces) {
			piece.name = part.editorId;
			piece.editorId = part.editorId;
			piece.nifPath = "meshes\\" + part.editorId + ".nif";
		}
		return pieces;
	};
}

placement::Outfit MakeOutfit(std::vector<placement::Part> parts) {
	placement::Outfit outfit;
	outfit.name = "Knight";
	outfit.outfitRecord = "Knights - Knight (Light Armor)";
	outfit.level = 8;
	outfit.parts = std::move(parts);
	return outfit;
}

const lldata::OutfitPiece& Piece(const lldata::OutfitEntry& entry, const std::string& editorId) {
	auto it = std::find_if(entry.pieces.begin(), entry.pieces.end(), [&](const auto& p) { return p.editorId == editorId; });
	REQUIRE(it != entry.pieces.end());
	return *it;
}

} // namespace

TEST_CASE("Parts in different Slots are all shown") {
	int groupCounter = 0;
	lldata::OutfitEntry entry = placement::BuildOutfitEntry(
		"Knights.esp", MakeOutfit({MakePart("Cuirass", {32}), MakePart("Boots", {37})}), FakePieces(), groupCounter);

	CHECK(entry.name == "Knight");
	CHECK(entry.editorId == "Knights - Knight (Light Armor)");
	CHECK(entry.sourcePlugin == "Knights.esp");
	CHECK(entry.minLevel == 8);
	CHECK(entry.pieces.size() == 2);
	CHECK(entry.useAnyGroups.empty());
	CHECK(Piece(entry, "Cuirass").useAnyPath.empty());
	CHECK(Piece(entry, "Boots").useAnyPath.empty());
	CHECK(entry.resolvedPieceCount == 2);
	CHECK(entry.unresolvedPieceCount == 0);
}

TEST_CASE("Parts sharing their Slots are variants of one choice") {
	int groupCounter = 4;
	lldata::OutfitEntry entry = placement::BuildOutfitEntry(
		"Knights.esp",
		MakeOutfit({MakePart("CuirassBlack", {32}), MakePart("CuirassRed", {32}), MakePart("Boots", {37})}),
		FakePieces(), groupCounter);

	REQUIRE(entry.useAnyGroups.size() == 1);
	const lldata::OutfitGroupInfo& group = entry.useAnyGroups[0];
	CHECK(group.groupId == 4);
	CHECK(groupCounter == 5);
	CHECK(group.parentGroupId == -1);
	REQUIRE(group.variants.size() == 2);
	CHECK(group.variants[0].label == "CuirassBlack");
	CHECK(group.variants[1].label == "CuirassRed");
	CHECK(entry.useAnyGroupNames.at(4) == group.label);
	CHECK(Piece(entry, "CuirassBlack").useAnyPath == std::vector<std::pair<int, int>>{{4, 0}});
	CHECK(Piece(entry, "CuirassRed").useAnyPath == std::vector<std::pair<int, int>>{{4, 1}});
	CHECK(Piece(entry, "Boots").useAnyPath.empty());
}

TEST_CASE("all pieces of a Part sit behind the Part's variant") {
	int groupCounter = 0;
	lldata::OutfitEntry entry = placement::BuildOutfitEntry(
		"Knights.esp", MakeOutfit({MakePart("Gown", {32}), MakePart("GownAlt", {32})}), FakePieces({}, 2),
		groupCounter);

	CHECK(entry.pieces.size() == 4);
	for (const auto& piece : entry.pieces)
		CHECK(piece.useAnyPath == std::vector<std::pair<int, int>>{{0, piece.editorId == "Gown" ? 0 : 1}});
}

TEST_CASE("a Part missing from the load order is a stub with a reason") {
	int groupCounter = 0;
	placement::Part missing = MakePart("Cape", {46});
	missing.plugin = "Capes.esp";
	missing.formId = 0x000812;
	lldata::OutfitEntry entry = placement::BuildOutfitEntry(
		"Knights.esp", MakeOutfit({MakePart("Cuirass", {32}), missing}), FakePieces({"Cape"}), groupCounter);

	CHECK(entry.pieces.size() == 2);
	CHECK(entry.resolvedPieceCount == 1);
	CHECK(entry.unresolvedPieceCount == 1);
	CHECK(Piece(entry, "Cape").nifPath.empty());
	CHECK(entry.loadDiagnostics.find("Cape") != std::string::npos);
	CHECK(entry.loadDiagnostics.find("000812") != std::string::npos);
	CHECK(entry.loadDiagnostics.find("Capes.esp") != std::string::npos);
}
