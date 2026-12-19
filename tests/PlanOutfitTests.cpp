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

TEST_CASE("Parts that share some of their Slots are variants of one choice") {
	int groupCounter = 0;
	lldata::OutfitEntry entry = placement::BuildOutfitEntry(
		"Knights.esp",
		MakeOutfit({MakePart("Boots", {37}), MakePart("Heels", {45, 37}), MakePart("Panty", {45}), MakePart("Cuirass", {32})}),
		FakePieces(), groupCounter);

	REQUIRE(entry.useAnyGroups.size() == 1);
	const lldata::OutfitGroupInfo& group = entry.useAnyGroups[0];
	CHECK(group.label == "Slots 37, 45");
	REQUIRE(group.variants.size() == 3);
	CHECK(group.variants[0].label == "Boots");
	CHECK(group.variants[1].label == "Heels");
	CHECK(group.variants[2].label == "Panty");
	CHECK(Piece(entry, "Panty").useAnyPath == std::vector<std::pair<int, int>>{{0, 2}});
	CHECK(Piece(entry, "Cuirass").useAnyPath.empty());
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

namespace {

placement::Part VanillaPart(const std::string& editorId, uint32_t formId, std::vector<int> slots) {
	placement::Part part;
	part.editorId = editorId;
	part.plugin = "Skyrim.esm";
	part.formId = formId;
	part.slots = std::move(slots);
	return part;
}

// The vanilla lists: cuirasses at levels 1 and 8, boots at level 1; no master defines MoLLiList.
placement::VanillaRecords FakeVanilla() {
	placement::VanillaRecords vanilla;
	vanilla.armo = [](const placement::RecordRef& ref) -> std::optional<placement::Part> {
		if (ref.editorId == "Unloaded")
			return std::nullopt;
		return VanillaPart(ref.editorId, ref.formId, {32});
	};
	vanilla.listArmors = [](const std::string& list) -> std::optional<std::vector<std::pair<int, placement::Part>>> {
		if (list == "Cuirasses")
			return std::vector<std::pair<int, placement::Part>>{{1, VanillaPart("HideCuirass", 0x13911, {32})},
																{1, VanillaPart("StuddedCuirass", 0x13915, {32})},
																{8, VanillaPart("LeatherCuirass", 0x3619E, {32})}};
		if (list == "Boots")
			return std::vector<std::pair<int, placement::Part>>{{1, VanillaPart("HideBoots", 0x13910, {37})}};
		return std::nullopt;
	};
	return vanilla;
}

std::vector<std::string> EditorIds(const std::vector<placement::Part>& parts) {
	std::vector<std::string> ids;
	for (const auto& part : parts)
		ids.push_back(part.editorId);
	return ids;
}

bool AnyNoteHas(const placement::ReplacedOutfit& replaced, const std::string& text) {
	return std::any_of(replaced.notes.begin(), replaced.notes.end(), [&](const std::string& note) { return note.find(text) != std::string::npos; });
}

placement::SublistPosition Position(const std::string& list, const std::string& vanillaItem, uint32_t formId) {
	placement::SublistPosition position;
	position.list = list;
	position.vanillaItem = placement::RecordRef{vanillaItem, "Skyrim.esm", formId};
	return position;
}

} // namespace

TEST_CASE("an enchanted Outfit replaces the vanilla items of its Sublist positions, each once") {
	placement::Outfit outfit = MakeOutfit({MakePart("Cuirass", {32})});
	outfit.enchantmentSublists = {Position("SublistA", "EnchCuirassA", 0x100), Position("SublistB", "EnchCuirassB", 0x200),
								  Position("SublistC", "EnchCuirassA", 0x100)};

	placement::ReplacedOutfit replaced = placement::FindReplaced(outfit, FakeVanilla());

	CHECK(EditorIds(replaced.outfit.parts) == std::vector<std::string>{"EnchCuirassA", "EnchCuirassB"});
	CHECK(replaced.outfit.parts[1].formId == 0x200u);
	CHECK(replaced.outfit.parts[1].slots == std::vector<int>{32});
	CHECK(replaced.outfit.level == 8);
}

TEST_CASE("a vanilla item that isn't in the load order stays a Part without Slots") {
	placement::Outfit outfit = MakeOutfit({MakePart("Cuirass", {32})});
	outfit.enchantmentSublists = {Position("SublistA", "Unloaded", 0x300)};

	placement::ReplacedOutfit replaced = placement::FindReplaced(outfit, FakeVanilla());

	REQUIRE(replaced.outfit.parts.size() == 1);
	CHECK(replaced.outfit.parts[0].editorId == "Unloaded");
	CHECK(replaced.outfit.parts[0].formId == 0x300u);
	CHECK(replaced.outfit.parts[0].slots.empty());
}

TEST_CASE("an Outfit in leveled lists replaces their vanilla entries at its Level") {
	placement::Outfit outfit = MakeOutfit({MakePart("Cuirass", {32})});
	outfit.level = 8;
	outfit.leveledLists = {"Cuirasses"};

	placement::ReplacedOutfit replaced = placement::FindReplaced(outfit, FakeVanilla());

	CHECK(EditorIds(replaced.outfit.parts) == std::vector<std::string>{"LeatherCuirass"});
	CHECK(AnyNoteHas(replaced, "Cuirasses: level 8"));
}

TEST_CASE("a list without entries at the Outfit's Level gives its entries at the highest level below") {
	placement::Outfit outfit = MakeOutfit({MakePart("Cuirass", {32}), MakePart("Boots", {37})});
	outfit.level = 6;
	outfit.leveledLists = {"Cuirasses", "Boots"};

	placement::ReplacedOutfit replaced = placement::FindReplaced(outfit, FakeVanilla());

	CHECK(EditorIds(replaced.outfit.parts) == std::vector<std::string>{"HideCuirass", "StuddedCuirass", "HideBoots"});
	CHECK(AnyNoteHas(replaced, "Cuirasses: level 1 (none at level 6)"));
}

TEST_CASE("a list no master of the game defines replaces nothing and is named") {
	placement::Outfit outfit = MakeOutfit({MakePart("Dress", {32})});
	outfit.level = 1;
	outfit.leveledLists = {"MoLLiList", "Boots"};

	placement::ReplacedOutfit replaced = placement::FindReplaced(outfit, FakeVanilla());

	CHECK(EditorIds(replaced.outfit.parts) == std::vector<std::string>{"HideBoots"});
	CHECK(AnyNoteHas(replaced, "MoLLiList"));
}

TEST_CASE("a vanilla item is the same whatever the case of its plugin's name") {
	placement::Outfit outfit = MakeOutfit({MakePart("Cuirass", {32})});
	placement::SublistPosition lowerCase = Position("SublistB", "Unloaded", 0x100);
	lowerCase.vanillaItem->plugin = "skyrim.esm";
	outfit.enchantmentSublists = {Position("SublistA", "Unloaded", 0x100), lowerCase};

	placement::ReplacedOutfit replaced = placement::FindReplaced(outfit, FakeVanilla());

	CHECK(replaced.outfit.parts.size() == 1);
}
