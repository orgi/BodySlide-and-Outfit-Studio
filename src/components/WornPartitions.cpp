/*
Which dismember partitions of the actor's meshes are drawn while several
pieces are worn.
*/

#include "WornPartitions.h"

#include <algorithm>

namespace wornparts {

namespace {

constexpr int kFirstSlot = 30;
constexpr int kLastSlot = 61;

bool IsSlot(int id) {
	return id >= kFirstSlot && id <= kLastSlot;
}

void AddReason(Drawn& drawn, const std::string& reason) {
	drawn.reasons += (drawn.reasons.empty() ? "" : "; ") + reason;
}

void Finish(Drawn& drawn) {
	drawn.nothing = !drawn.hidden.empty() && std::all_of(drawn.hidden.begin(), drawn.hidden.end(), [](bool hidden) { return hidden; });
}

} // namespace

bool HasSlot(std::uint32_t slots, int slot) {
	return IsSlot(slot) && (slots & (1u << (slot - kFirstSlot))) != 0;
}

Drawn DrawnOfPiece(const std::vector<std::uint16_t>& ids, const Addon& own, const std::vector<const Addon*>& others) {
	Drawn drawn;
	for (const std::uint16_t id : ids) {
		bool hidden = false;
		if (IsSlot(id) && own.slots != 0) {
			const std::string partition = "partition " + std::to_string(id);
			if (!HasSlot(own.slots, id)) {
				hidden = true;
				AddReason(drawn, partition + " is hidden, the addon doesn't have the slot");
			}
			else {
				for (const Addon* other : others) {
					if (!HasSlot(other->slots, id) || other->priority < own.priority)
						continue;
					const std::string priorities = " (priority " + std::to_string(other->priority) + ", own " + std::to_string(own.priority) + ")";
					if (other->priority > own.priority) {
						hidden = true;
						AddReason(drawn, partition + " is hidden by '" + other->name + "'" + priorities);
						break;
					}
					AddReason(drawn, partition + " is contested by '" + other->name + "'" + priorities);
				}
			}
		}
		drawn.hidden.push_back(hidden);
	}
	Finish(drawn);
	return drawn;
}

Drawn DrawnOfActor(const std::vector<std::uint16_t>& ids, const std::set<int>& covered) {
	Drawn drawn;
	for (const std::uint16_t id : ids) {
		const int slot = id == 131 || id == 141 || id == 143 ? id - 100 : id;
		const bool hidden = IsSlot(slot) && covered.count(slot) != 0;
		if (hidden)
			AddReason(drawn, "partition " + std::to_string(id) + " is hidden, slot " + std::to_string(slot) + " is covered");
		drawn.hidden.push_back(hidden);
	}
	Finish(drawn);
	return drawn;
}

} // namespace wornparts
