/*
Which dismember partitions of the actor's meshes are drawn while several
pieces are worn. The game draws every partition of a BSDismemberSkinInstance
on its own; a mesh with a plain NiSkinInstance has none and is drawn whole.
*/

#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace wornparts {

/// A worn armor addon (ARMA), which competes with the others for the biped slots.
struct Addon {
	std::string name;		 // for the log
	std::uint32_t slots = 0; // BOD2 / BODT: bit 0 is slot 30; 0 = not known
	int priority = 0;		 // DNAM, for the actor's sex
};

/// What is drawn of a mesh.
struct Drawn {
	std::vector<bool> hidden; // for each of its partitions
	bool nothing = false;	  // every partition is hidden
	std::string reasons;	  // why, for the log; empty if all of it is drawn and no slot is contested
};

/// Whether the slot mask of an addon has ``slot`` (30 to 61).
bool HasSlot(std::uint32_t slots, int slot);

/// The partitions (their ids, in the mesh's order) of a mesh of the addon
/// ``own`` while ``others`` are worn too. A partition of a biped slot is drawn
/// if the slot is one of ``own`` and no other addon with a higher priority has
/// it. With the same priority both are drawn, and the reasons say so: which of
/// them the game draws isn't known from the records. Ids that aren't biped
/// slots are drawn.
Drawn DrawnOfPiece(const std::vector<std::uint16_t>& ids, const Addon& own, const std::vector<const Addon*>& others);

/// The partitions of a mesh of the actor's body or head while the biped slots
/// ``covered`` are taken by worn pieces. Head meshes number the partitions of
/// hair (31), long hair (41) and ears (43) a hundred higher.
Drawn DrawnOfActor(const std::vector<std::uint16_t>& ids, const std::set<int>& covered);

} // namespace wornparts
