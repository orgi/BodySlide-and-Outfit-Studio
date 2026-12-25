// Tests for the dismember partitions drawn while several pieces are worn.

#include "../lib/doctest/doctest.h"

#include "../src/components/WornPartitions.h"

using wornparts::Addon;
using wornparts::Drawn;
using wornparts::DrawnOfActor;
using wornparts::DrawnOfPiece;

namespace {

std::uint32_t Slots(std::initializer_list<int> slots) {
	std::uint32_t mask = 0;
	for (int slot : slots)
		mask |= 1u << (slot - 30);
	return mask;
}

const Addon kCuirass{"Cuirass", Slots({32, 34, 38}), 5};
const Addon kBoots{"Boots", Slots({37, 38}), 10};

} // namespace

TEST_CASE("An addon has the slots of its mask") {
	CHECK(wornparts::HasSlot(Slots({30, 61}), 30));
	CHECK(wornparts::HasSlot(Slots({30, 61}), 61));
	CHECK_FALSE(wornparts::HasSlot(Slots({30, 61}), 32));
	CHECK_FALSE(wornparts::HasSlot(0xFFFFFFFFu, 29));
	CHECK_FALSE(wornparts::HasSlot(0xFFFFFFFFu, 62));
	CHECK_FALSE(wornparts::HasSlot(0xFFFFFFFFu, 131));
}

TEST_CASE("Only the partitions outside the addon's slots are hidden") {
	const Drawn drawn = DrawnOfPiece({32, 37}, Addon{"Dress", Slots({32}), 0}, {});
	CHECK(drawn.hidden == std::vector<bool>{false, true});
	CHECK_FALSE(drawn.nothing);
	CHECK(drawn.reasons == "partition 37 is hidden, the addon doesn't have the slot");
}

TEST_CASE("Nothing is drawn if no partition is a slot of the addon") {
	const Drawn drawn = DrawnOfPiece({37}, Addon{"Dress", Slots({32}), 0}, {});
	CHECK(drawn.nothing);
}

TEST_CASE("A slot goes to the addon with the higher priority") {
	const Drawn cuirass = DrawnOfPiece({32, 34, 38}, kCuirass, {&kBoots});
	CHECK(cuirass.hidden == std::vector<bool>{false, false, true});
	CHECK(cuirass.reasons == "partition 38 is hidden by 'Boots' (priority 10, own 5)");

	const Drawn boots = DrawnOfPiece({37, 38}, kBoots, {&kCuirass});
	CHECK(boots.hidden == std::vector<bool>{false, false});
	CHECK(boots.reasons.empty());
}

TEST_CASE("With the same priority both are drawn and the reasons say so") {
	const Addon stockings{"Stockings", Slots({38}), 5};
	const Drawn drawn = DrawnOfPiece({38}, stockings, {&kCuirass});
	CHECK(drawn.hidden == std::vector<bool>{false});
	CHECK_FALSE(drawn.nothing);
	CHECK(drawn.reasons == "partition 38 is contested by 'Cuirass' (priority 5, own 5)");
}

TEST_CASE("A piece's partitions that aren't biped slots are drawn") {
	const Drawn drawn = DrawnOfPiece({0, 131, 230}, kCuirass, {&kBoots});
	CHECK(drawn.hidden == std::vector<bool>{false, false, false});
	CHECK(drawn.reasons.empty());
}

TEST_CASE("An addon without known slots hides none of its partitions") {
	const Drawn drawn = DrawnOfPiece({32, 38}, Addon{"Unknown", 0, 0}, {&kBoots});
	CHECK(drawn.hidden == std::vector<bool>{false, false});
}

TEST_CASE("A mesh without partitions is drawn") {
	CHECK_FALSE(DrawnOfPiece({}, kCuirass, {&kBoots}).nothing);
	CHECK_FALSE(DrawnOfActor({}, {32}).nothing);
}

TEST_CASE("Worn pieces hide the body's partitions of the slots they cover") {
	const Drawn boots = DrawnOfActor({32, 34, 38}, {37, 38});
	CHECK(boots.hidden == std::vector<bool>{false, false, true});
	CHECK_FALSE(boots.nothing);

	CHECK(DrawnOfActor({32}, {32}).nothing);
}

TEST_CASE("Head meshes number hair, long hair and ears a hundred higher") {
	const Drawn hood = DrawnOfActor({131, 141}, {31});
	CHECK(hood.hidden == std::vector<bool>{true, false});
	CHECK(DrawnOfActor({131, 141}, {31, 41}).nothing);
	CHECK(DrawnOfActor({230, 143}, {43}).hidden == std::vector<bool>{false, true});
	CHECK(DrawnOfActor({130}, {30}).hidden == std::vector<bool>{false});
}
