/*
 * LeveledListData — editing plugins: an NPC's skin with new texture sets.
 *
 * Rules in docs/leveled-list-viewer.md → Editing plugins.
 */

#include "LeveledListData.h"
#include "../files/ESPEditor.h"
#include "../files/ESPReader.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>

#include <wx/log.h>

namespace lldata {

namespace {

const char* const kPartNames[3] = {"body", "hands", "feet"};
const char* const kPartSuffixes[3] = {"Body", "Hands", "Feet"};
const uint32_t kPartSlots[3] = {1u << 2, 1u << 3, 1u << 7}; // biped slots 32, 33, 37
const char* const kTextureTypes[8] = {"TX00", "TX01", "TX02", "TX03", "TX04", "TX05", "TX06", "TX07"};
constexpr uint16_t kTxstModelSpaceNormals = 0x0004; // TXST DNAM: Has Model Space Normal Map
constexpr uint16_t kFormVersion = 44;				 // Skyrim Special Edition

// The subrecord order of the records the editor changes, as the Creation Kit writes them.
const std::vector<std::string> kNpcOrder = {"EDID", "VMAD", "OBND", "ACBS", "SNAM", "INAM", "VTCK", "TPLT", "RNAM", "SPCT", "SPLO", "DEST", "DSTD", "DMDL", "DMDT",
											"DMDS", "DSTF", "WNAM", "ANAM", "ATKR", "ATKD", "ATKE", "SPOR", "OCOR", "GWOR", "ECOR", "PRKZ", "PRKR", "COCT", "CNTO",
											"COED", "AIDT", "PKID", "KSIZ", "KWDA", "CNAM", "FULL", "SHRT", "DATA", "DNAM", "PNAM", "HCLF", "ZNAM", "GNAM", "NAM5",
											"NAM6", "NAM7", "NAM8", "CSDT", "CSDI", "CSDC", "CSCR", "DOFT", "SOFT", "DPLT", "CRIF", "FTST", "QNAM", "NAM9", "NAMA",
											"TINI", "TINC", "TINV", "TIAS"};
const std::vector<std::string> kArmaOrder = {"EDID", "BODT", "BOD2", "RNAM", "DNAM", "MOD2", "MO2T", "MO2S", "MOD3", "MO3T", "MO3S", "MOD4",
											 "MO4T", "MO4S", "MOD5", "MO5T", "MO5S", "NAM0", "NAM1", "NAM2", "NAM3", "MODL", "SNDD", "ONAM"};
const std::vector<std::string> kTxstOrder = {"EDID", "OBND", "TX00", "TX01", "TX02", "TX03", "TX04", "TX05", "TX06", "TX07", "DODT", "DNAM"};
const std::vector<std::string> kArmoOrder = {"EDID", "VMAD", "OBND", "FULL"};

std::string Lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

std::string FileNameOf(const std::string& path) {
	return path.substr(path.find_last_of("/\\") + 1);
}

std::string HexId(uint32_t id) {
	char buf[12];
	std::snprintf(buf, sizeof(buf), "%08X", id);
	return buf;
}

std::vector<uint8_t> ZString(const std::string& text) {
	std::vector<uint8_t> data(text.begin(), text.end());
	data.push_back(0);
	return data;
}

std::vector<uint8_t> U32Bytes(uint32_t value) {
	std::vector<uint8_t> data(4);
	std::memcpy(data.data(), &value, 4);
	return data;
}

uint32_t ReadU32(const std::vector<uint8_t>& data, size_t offset = 0) {
	uint32_t value = 0;
	if (data.size() >= offset + 4)
		std::memcpy(&value, data.data() + offset, 4);
	return value;
}

// Replaces the first subrecord of the type, or inserts it where `order` puts it.
void SetSubrecord(esp::Record& record, const std::string& type, std::vector<uint8_t> data, const std::vector<std::string>& order) {
	for (auto& sr : record.subrecords) {
		if (sr.type == type) {
			sr.data = std::move(data);
			return;
		}
	}
	const size_t rank = static_cast<size_t>(std::find(order.begin(), order.end(), type) - order.begin());
	auto pos = std::find_if(record.subrecords.begin(), record.subrecords.end(), [&](const esp::Subrecord& sr) {
		auto it = std::find(order.begin(), order.end(), sr.type);
		return it != order.end() && static_cast<size_t>(it - order.begin()) > rank;
	});
	esp::Subrecord sr;
	sr.type = type;
	sr.data = std::move(data);
	record.subrecords.insert(pos, std::move(sr));
}

void RemoveSubrecords(esp::Record& record, const std::string& type) {
	record.subrecords.erase(std::remove_if(record.subrecords.begin(), record.subrecords.end(), [&](const esp::Subrecord& sr) { return sr.type == type; }), record.subrecords.end());
}

// A record as the plugin with its winning version stores it.
struct SourceRecord {
	esp::Record record;
	std::vector<std::string> masters;
	std::string plugin;
	const std::string& PluginOf(uint32_t formId) const { return (formId >> 24) < masters.size() ? masters[formId >> 24] : plugin; }
};

// Reads the plugins records are copied from, each once.
class SourceReader {
public:
	bool Read(const std::string& path, const std::string& type, const std::string& definingPlugin, uint32_t localId, SourceRecord& out, std::string& error) {
		auto& reader = readers[path];
		if (!reader) {
			reader = std::make_unique<esp::ESPReader>();
			if (!reader->Load(path, {"NPC_", "ARMO", "ARMA", "TXST"})) {
				error = "can't read " + path;
				reader.reset();
				return false;
			}
		}
		out = SourceRecord();
		out.masters = reader->GetMasters();
		out.plugin = reader->GetFilename();
		size_t fileIndex = out.masters.size();
		for (size_t i = 0; i < out.masters.size(); ++i) {
			if (Lower(out.masters[i]) == Lower(definingPlugin))
				fileIndex = i;
		}
		if (fileIndex == out.masters.size() && Lower(out.plugin) != Lower(definingPlugin)) {
			error = out.plugin + " doesn't have " + definingPlugin + " as master";
			return false;
		}
		const esp::Record* record = reader->GetRecordByFormId((static_cast<uint32_t>(fileIndex) << 24) | (localId & 0x00FFFFFFu));
		if (!record || record->type != type) {
			error = out.plugin + " has no " + type + " record " + HexId(localId) + " of " + definingPlugin;
			return false;
		}
		out.record = *record;

		// A plugin the record is copied into has its names inline.
		if (reader->IsLocalized()) {
			const auto* table = &reader->GetStringTable();
			if (table->empty()) {
				auto& archived = strings[Lower(out.plugin)];
				if (archived.empty())
					archived = LoadStringsFromBSA(out.plugin);
				table = &archived;
			}
			for (auto& sr : out.record.subrecords) {
				if ((sr.type == "FULL" || sr.type == "SHRT" || sr.type == "DESC") && sr.data.size() == 4) {
					// String id 0 is an empty text.
					if (ReadU32(sr.data) == 0) {
						sr.data = ZString(std::string());
						continue;
					}
					// Descriptions are in the .DLSTRINGS files, which aren't read.
					auto it = sr.type == "DESC" ? table->end() : table->find(ReadU32(sr.data));
					if (it == table->end()) {
						error = "the " + sr.type + " text of " + type + " " + HexId(localId) + " isn't in the strings files of " + out.plugin;
						return false;
					}
					sr.data = ZString(it->second);
				}
			}
		}
		return true;
	}

private:
	std::map<std::string, std::unique_ptr<esp::ESPReader>> readers;
	std::map<std::string, std::unordered_map<uint32_t, std::string>> strings;
};

// Plugin names a record refers to, by lower-case name.
using PluginNames = std::map<std::string, std::string>;

bool CollectPlugins(const SourceRecord& source, PluginNames& out, std::string& error) {
	esp::Record copy = source.record;
	return esp::VisitFormIds(
		copy,
		[&](uint32_t& formId) {
			const std::string& plugin = source.PluginOf(formId);
			out.emplace(Lower(plugin), plugin);
		},
		error);
}

bool RemapToTarget(SourceRecord& source, const esp::PluginEditor& target, std::string& error) {
	std::string missing;
	if (!esp::VisitFormIds(
			source.record,
			[&](uint32_t& formId) {
				const int index = target.FileIndex(source.PluginOf(formId));
				if (index < 0)
					missing = source.PluginOf(formId);
				else
					formId = (static_cast<uint32_t>(index) << 24) | (formId & 0x00FFFFFFu);
			},
			error))
		return false;
	if (!missing.empty()) {
		error = target.FileName() + " lacks the master " + missing;
		return false;
	}
	return true;
}

// Flags, masters and top-level group labels of a plugin, without reading its records.
bool ReadPluginOutline(const std::string& path, uint32_t& flags, std::vector<std::string>& masters, std::set<std::string>& labels) {
	std::ifstream file(std::filesystem::path(path), std::ios::binary);
	uint8_t header[24];
	if (!file.read(reinterpret_cast<char*>(header), sizeof(header)) || std::memcmp(header, "TES4", 4) != 0)
		return false;
	uint32_t size = 0;
	std::memcpy(&size, header + 4, 4);
	std::memcpy(&flags, header + 8, 4);
	std::vector<uint8_t> data(size);
	if (!file.read(reinterpret_cast<char*>(data.data()), size))
		return false;
	for (size_t pos = 0; pos + 6 <= data.size();) {
		uint16_t length = 0;
		std::memcpy(&length, &data[pos + 4], 2);
		if (std::memcmp(&data[pos], "MAST", 4) == 0 && pos + 6 + length <= data.size())
			masters.emplace_back(reinterpret_cast<const char*>(&data[pos + 6]), std::find(data.begin() + pos + 6, data.begin() + pos + 6 + length, 0) - (data.begin() + pos + 6));
		pos += 6 + length;
	}
	while (file.read(reinterpret_cast<char*>(header), sizeof(header))) {
		if (std::memcmp(header, "GRUP", 4) != 0)
			return false;
		std::memcpy(&size, header + 4, 4);
		if (size < sizeof(header))
			return false;
		labels.emplace(reinterpret_cast<const char*>(header + 8), 4);
		file.seekg(size - sizeof(header), std::ios::cur);
	}
	return true;
}

// The ARMA of a skin for a body slot, as the engine picks it: the first for the race, else the first at all.
FormId FindSkinArma(const CachedArmo& armo, const std::unordered_map<FormId, CachedARMA>& armaCache, uint32_t slot, FormId race) {
	for (int pass = 0; pass < 2; ++pass) {
		for (FormId armaId : armo.armatureIds) {
			auto it = armaCache.find(armaId);
			if (it == armaCache.end() || (it->second.bodySlotFlags & slot) == 0)
				continue;
			const auto& races = it->second.additionalRaceFormIds;
			if (pass == 0 && race != 0 && it->second.raceFormId != race && std::find(races.begin(), races.end(), race) == races.end())
				continue;
			return armaId;
		}
	}
	return 0;
}

std::string Timestamp() {
	std::time_t now = std::time(nullptr);
	char buf[32];
	std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", std::localtime(&now));
	return buf;
}

// Copies a file into the backup folder; false with `error` set if it fails.
bool BackupFile(const std::string& path, const std::string& backupDir, std::string& error) {
	std::error_code ec;
	std::filesystem::create_directories(std::filesystem::path(backupDir), ec);
	const std::filesystem::path backup = std::filesystem::path(backupDir) / (FileNameOf(path) + "." + Timestamp() + ".bak");
	if (ec || !std::filesystem::copy_file(std::filesystem::path(path), backup, std::filesystem::copy_options::overwrite_existing, ec)) {
		error = "can't back up " + path + " into " + backupDir + (ec ? ": " + ec.message() : std::string());
		return false;
	}
	wxLogMessage("LeveledListData: backed up %s as %s", path, backup.string());
	return true;
}

} // namespace

struct LeveledListData::SkinPlan {
	const NPCEntry* npc = nullptr;
	NpcSkinInfo winner;
	std::string winnerName;
	FormId race = 0;
	FormId armo = 0; // the skin ARMO the NPC wears
	CachedArmo armoRecord;
	std::array<FormId, 3> armas{}; // the skin's ARMA per body part; 0 if none
	bool female = false;
};

std::string LeveledListData::GlobalPluginPath(uint16_t globalIdx) const {
	if (globalIdx < espMasters.size()) {
		if (mainEspLoaded) {
			std::string path = ResolveCaseInsensitive(espDirectory, espMasters[globalIdx]);
			if (!path.empty())
				return path;
		}
		return PluginPath(espMasters[globalIdx]);
	}
	if (globalIdx == espMasters.size())
		return espFilename.empty() ? std::string() : espDirectory + espFilename;
	const size_t di = static_cast<size_t>(globalIdx) - espMasters.size() - 1;
	return di < dynamicMasters.size() ? dynamicMasters[di] : std::string();
}

bool LeveledListData::PlanNpcSkin(const NpcKey& npc, SkinPlan& plan, std::string& error) {
	plan = SkinPlan();
	plan.npc = FindNpc(npc);
	auto winner = npcSkinOverrides.find(npc);
	if (!plan.npc || winner == npcSkinOverrides.end()) {
		error = "the NPC " + NpcKeyText(npc) + " isn't loaded";
		return false;
	}
	plan.winner = winner->second;
	plan.winnerName = FileNameOf(plan.winner.sourcePlugin);
	plan.female = plan.npc->isFemale;
	if (plan.winner.traitsFromTemplate) {
		error = plan.npc->editorId + " takes its traits, and with them its skin, from its template (" + plan.winnerName + ")";
		return false;
	}
	EffectiveRace race = GetEffectiveNpcRace(npc);
	plan.race = race.formId;
	plan.armo = plan.winner.remappedWnam != 0 ? plan.winner.remappedWnam : race.skinArmoFormId;
	if (plan.armo == 0) {
		error = plan.npc->editorId + " has no skin: no WNAM, and its race '" + race.editorId + "' has none";
		return false;
	}
	auto armo = armoCache.find(plan.armo);
	if (armo == armoCache.end()) {
		error = "the skin " + RecordKeyText(plan.armo) + " of " + plan.npc->editorId + " isn't loaded";
		return false;
	}
	plan.armoRecord = armo->second;
	for (int part = 0; part < 3; ++part)
		plan.armas[part] = FindSkinArma(plan.armoRecord, armaCache, kPartSlots[part], plan.race);
	if (plan.armas[0] == 0 && plan.armas[1] == 0 && plan.armas[2] == 0) {
		error = "the skin " + plan.armoRecord.editorId + " has no ARMA for the body, hands or feet of the race '" + race.editorId + "'";
		return false;
	}
	return true;
}

NpcSkinEditInfo LeveledListData::GetNpcSkinEditInfo(const NpcKey& npc) {
	NpcSkinEditInfo info;
	SkinPlan plan;
	if (!PlanNpcSkin(npc, plan, info.error)) {
		wxLogError("Body textures: %s", info.error);
		return info;
	}
	info.winnerPlugin = plan.winnerName;
	info.female = plan.female;
	info.skinText = plan.armoRecord.editorId + " [" + LookupGlobalPluginName(FormIdPlugin(plan.armo)) + "]";
	for (int part = 0; part < 3; ++part)
		info.hasPart[part] = plan.armas[part] != 0;

	// The masters the copied records need: the skin's records, and the NPC's record for plugins that don't have it.
	SourceReader sources;
	PluginNames skinMasters;
	PluginNames npcMasters;
	SourceRecord source;
	std::string error;
	bool ok = sources.Read(GlobalPluginPath(plan.armoRecord.sourcePlugin), "ARMO", LookupGlobalPluginName(FormIdPlugin(plan.armo)), FormIdLocal(plan.armo), source, error) &&
			  CollectPlugins(source, skinMasters, error);
	for (int part = 0; ok && part < 3; ++part) {
		if (plan.armas[part] == 0)
			continue;
		const CachedARMA& arma = armaCache.at(plan.armas[part]);
		ok = sources.Read(GlobalPluginPath(arma.sourcePlugin), "ARMA", LookupGlobalPluginName(FormIdPlugin(plan.armas[part])), FormIdLocal(plan.armas[part]), source, error) &&
			 CollectPlugins(source, skinMasters, error);
	}
	ok = ok && sources.Read(plan.winner.sourcePlugin, "NPC_", plan.npc->plugin, npc.second, source, error) && CollectPlugins(source, npcMasters, error);
	if (!ok) {
		info.error = "the NPC's records can't be copied: " + error;
		wxLogError("Body textures: %s", info.error);
		return info;
	}
	npcMasters.emplace(Lower(plan.npc->plugin), plan.npc->plugin);

	// A plugin can take the override if it holds the NPC's winning record or
	// loads after it, isn't official, a master file or localized, and has the
	// masters the records need or can get them.
	auto consider = [&](const std::string& name, const std::string& path, bool official, bool holdsNpc) {
		if (official) {
			info.excluded.push_back(name + ": base game or Creation Club plugin");
			return;
		}
		if (Lower(std::filesystem::path(name).extension().string()) == ".esm") {
			info.excluded.push_back(name + ": master file");
			return;
		}
		OverrideTarget target;
		target.name = name;
		target.path = path;
		target.holdsNpc = holdsNpc;
		uint32_t flags = 0;
		std::vector<std::string> masters;
		std::set<std::string> labels;
		if (target.path.empty() || !ReadPluginOutline(target.path, flags, masters, labels)) {
			info.excluded.push_back(name + ": can't be read");
			wxLogError("Body textures: can't read %s", name);
			return;
		}
		if ((flags & 0x80) != 0) {
			info.excluded.push_back(name + ": localized (its texts are in strings files)");
			return;
		}
		PluginNames needed = skinMasters;
		if (!holdsNpc)
			needed.insert(npcMasters.begin(), npcMasters.end());
		needed.erase(Lower(name));
		for (auto& master : masters)
			needed.erase(Lower(master));
		for (auto& [lower, masterName] : needed)
			target.missingMasters.push_back(masterName);
		std::sort(target.missingMasters.begin(), target.missingMasters.end(), [&](const std::string& a, const std::string& b) { return PluginRank(a) < PluginRank(b); });
		if (!target.missingMasters.empty()) {
			std::string unknown;
			for (auto& label : labels) {
				if (!esp::KnowsFormIds(label))
					unknown += (unknown.empty() ? "" : ", ") + label;
			}
			if (!unknown.empty()) {
				std::string missing;
				for (auto& masterName : target.missingMasters)
					missing += (missing.empty() ? "" : ", ") + masterName;
				info.excluded.push_back(name + ": lacks the masters " + missing + ", which can't be added to a plugin with " + unknown + " records");
				return;
			}
		}
		info.targets.push_back(std::move(target));
	};

	const size_t winnerRank = PluginRank(plan.winnerName);
	const auto& loadOrder = GetEngineLoadOrder();
	for (size_t rank = winnerRank; rank < loadOrder.size(); ++rank)
		consider(loadOrder[rank].name, PluginPath(loadOrder[rank].name), loadOrder[rank].official, rank == winnerRank);
	// A plugin created for an earlier change of the NPC, not in the load order yet.
	if (winnerRank >= loadOrder.size() && createdPlugins.count(Lower(plan.winnerName)))
		consider(plan.winnerName, plan.winner.sourcePlugin, false, true);
	wxLogMessage("Body textures: NPC %s wears %s; winning record in %s; %zu plugins can take the override, %zu can't",
				 NpcKeyText(npc),
				 info.skinText,
				 info.winnerPlugin,
				 info.targets.size(),
				 info.excluded.size());
	return info;
}

bool LeveledListData::SaveNpcSkin(const NpcKey& npc, const NpcSkinChange& change, const std::string& targetPath, bool create, bool light, const std::string& backupDir, std::string& error) {
	auto fail = [&](const std::string& message) {
		error = message;
		wxLogError("Body textures: %s", message);
		return false;
	};
	if (!change.changed[0] && !change.changed[1] && !change.changed[2])
		return fail("no texture set was changed");

	SkinPlan plan;
	if (!PlanNpcSkin(npc, plan, error))
		return fail(error);
	for (int part = 0; part < 3; ++part) {
		if (change.changed[part] && plan.armas[part] == 0)
			return fail("the skin " + plan.armoRecord.editorId + " has no ARMA for the " + kPartNames[part] + " of the NPC's race");
		if (change.changed[part] && change.textures[part][0].empty())
			return fail(std::string("the ") + kPartNames[part] + " needs a diffuse texture");
	}

	// The plugin the override goes into.
	const std::string targetName = FileNameOf(targetPath);
	esp::PluginEditor target;
	bool holdsNpc = false;
	if (create) {
		const std::string extension = Lower(std::filesystem::path(targetName).extension().string());
		if (extension != ".esp" && extension != ".esl")
			return fail(targetName + ": a new plugin needs the extension .esp or .esl");
		std::error_code ec;
		uint16_t loadedIdx = 0;
		if (std::filesystem::exists(std::filesystem::path(targetPath), ec) || FindLoadedPlugin(targetName, loadedIdx))
			return fail(targetName + " exists already");
		target.Create(targetName, light);
	}
	else {
		NpcSkinEditInfo info = GetNpcSkinEditInfo(npc);
		auto it = std::find_if(info.targets.begin(), info.targets.end(), [&](const OverrideTarget& t) { return Lower(t.name) == Lower(targetName); });
		if (it == info.targets.end()) {
			auto reason = std::find_if(info.excluded.begin(), info.excluded.end(), [&](const std::string& e) { return Lower(e).rfind(Lower(targetName) + ":", 0) == 0; });
			return fail(reason != info.excluded.end() ? *reason : targetName + " doesn't load after " + plan.winnerName + ", the plugin with the NPC's winning record");
		}
		holdsNpc = it->holdsNpc;
		std::string loadError;
		if (!target.Load(targetPath, loadError))
			return fail(loadError);
	}
	uint16_t targetSlot = 0;
	const bool targetLoaded = !create && FindLoadedPlugin(targetName, targetSlot);

	// Records the target defines and has the winning version of are changed in
	// place when nothing else uses them: the skin when no other NPC and no race
	// wears it, its ARMAs when no other ARMO lists them, their texture sets when
	// no other ARMA uses them. Everything else is copied into the target.
	auto ownedByTarget = [&](FormId formId, uint16_t sourceSlot) { return targetLoaded && FormIdPlugin(formId) == targetSlot && sourceSlot == targetSlot; };
	bool armoInPlace = ownedByTarget(plan.armo, plan.armoRecord.sourcePlugin);
	for (auto& [key, skin] : npcSkinOverrides) {
		if (armoInPlace && key != npc && skin.remappedWnam == plan.armo)
			armoInPlace = false;
	}
	for (auto& [raceId, race] : raceCache) {
		if (armoInPlace && race.skinFormId == plan.armo)
			armoInPlace = false;
	}

	struct ArmaPlan {
		FormId armaId = 0;
		int texturePart = 0; // the part whose textures the ARMA gets
		std::string parts;	 // editor ID suffix of the parts it covers
		bool inPlace = false;
		FormId oldTxst = 0;
		bool txstInPlace = false;
		SourceRecord source; // copied ARMA
		SourceRecord txstSource;
		uint32_t newArma = 0; // target FormIDs
		uint32_t newTxst = 0;
	};
	std::vector<ArmaPlan> armaPlans;
	for (int part = 0; part < 3; ++part) {
		if (!change.changed[part])
			continue;
		auto same = std::find_if(armaPlans.begin(), armaPlans.end(), [&](const ArmaPlan& a) { return a.armaId == plan.armas[part]; });
		if (same != armaPlans.end()) {
			if (change.textures[part] != change.textures[same->texturePart])
				wxLogWarning("Body textures: one ARMA covers the %s and the %s; it gets the textures of the %s", kPartNames[same->texturePart], kPartNames[part], kPartNames[same->texturePart]);
			same->parts += kPartSuffixes[part];
			continue;
		}
		ArmaPlan arma;
		arma.armaId = plan.armas[part];
		arma.texturePart = part;
		arma.parts = kPartSuffixes[part];
		const CachedARMA& cached = armaCache.at(arma.armaId);
		arma.inPlace = armoInPlace && ownedByTarget(arma.armaId, cached.sourcePlugin);
		for (auto& [armoId, armo] : armoCache) {
			if (arma.inPlace && armoId != plan.armo && std::find(armo.armatureIds.begin(), armo.armatureIds.end(), arma.armaId) != armo.armatureIds.end())
				arma.inPlace = false;
		}
		arma.oldTxst = plan.female ? cached.skinTextureFemale : cached.skinTextureMale;
		auto txst = txstCache.find(arma.oldTxst);
		arma.txstInPlace = arma.inPlace && txst != txstCache.end() && ownedByTarget(arma.oldTxst, txst->second.sourcePlugin);
		for (auto& [armaId, other] : armaCache) {
			if (!arma.txstInPlace || armaId == arma.armaId)
				continue;
			bool uses = other.skinTextureFemale == arma.oldTxst || other.skinTextureMale == arma.oldTxst;
			for (auto& alt : other.altTexFemale)
				uses = uses || alt.txstFormId == arma.oldTxst;
			for (auto& alt : other.altTexMale)
				uses = uses || alt.txstFormId == arma.oldTxst;
			if (uses)
				arma.txstInPlace = false;
		}
		armaPlans.push_back(std::move(arma));
	}

	// Read the copied records and the masters they need. The fields the
	// editor sets are cleared first, so their old references need no master.
	SourceReader sources;
	PluginNames needed;
	const char* skinTextureType = plan.female ? "NAM1" : "NAM0";
	auto clear = [](esp::Record& record, const char* type) {
		for (auto& sr : record.subrecords) {
			if (sr.type == type && sr.data.size() >= 4)
				std::memset(sr.data.data(), 0, 4);
		}
	};
	SourceRecord npcSource;
	if (!holdsNpc) {
		if (!sources.Read(plan.winner.sourcePlugin, "NPC_", plan.npc->plugin, npc.second, npcSource, error))
			return fail(error);
		clear(npcSource.record, "WNAM");
		if (!CollectPlugins(npcSource, needed, error))
			return fail(error);
		needed.emplace(Lower(plan.npc->plugin), plan.npc->plugin);
	}
	SourceRecord armoSource;
	std::vector<size_t> replacedModl; // MODL subrecords of the copied ARMO that get new ARMAs, with their ArmaPlan
	std::vector<size_t> replacedModlPlan;
	if (!armoInPlace) {
		if (!sources.Read(GlobalPluginPath(plan.armoRecord.sourcePlugin), "ARMO", LookupGlobalPluginName(FormIdPlugin(plan.armo)), FormIdLocal(plan.armo), armoSource, error))
			return fail(error);
		for (size_t i = 0; i < armoSource.record.subrecords.size(); ++i) {
			auto& sr = armoSource.record.subrecords[i];
			if (sr.type != "MODL" || sr.data.size() < 4)
				continue;
			const uint32_t formId = ReadU32(sr.data);
			for (size_t a = 0; a < armaPlans.size(); ++a) {
				if (Lower(armoSource.PluginOf(formId)) == Lower(LookupGlobalPluginName(FormIdPlugin(armaPlans[a].armaId))) && (formId & 0x00FFFFFFu) == FormIdLocal(armaPlans[a].armaId)) {
					std::memset(sr.data.data(), 0, 4);
					replacedModl.push_back(i);
					replacedModlPlan.push_back(a);
				}
			}
		}
		if (!CollectPlugins(armoSource, needed, error))
			return fail(error);
	}
	for (auto& arma : armaPlans) {
		if (!arma.inPlace) {
			const CachedARMA& cached = armaCache.at(arma.armaId);
			if (!sources.Read(GlobalPluginPath(cached.sourcePlugin), "ARMA", LookupGlobalPluginName(FormIdPlugin(arma.armaId)), FormIdLocal(arma.armaId), arma.source, error))
				return fail(error);
			clear(arma.source.record, skinTextureType);
			if (!CollectPlugins(arma.source, needed, error))
				return fail(error);
		}
		// A new texture set keeps the flags of the one it replaces.
		auto txst = txstCache.find(arma.oldTxst);
		if (!arma.txstInPlace && txst != txstCache.end() &&
			!sources.Read(GlobalPluginPath(txst->second.sourcePlugin), "TXST", LookupGlobalPluginName(FormIdPlugin(arma.oldTxst)), FormIdLocal(arma.oldTxst), arma.txstSource, error))
			return fail(error);
	}

	needed.erase(Lower(targetName));
	std::vector<std::string> newMasters;
	for (auto& [lower, name] : needed)
		newMasters.push_back(name);
	std::sort(newMasters.begin(), newMasters.end(), [&](const std::string& a, const std::string& b) { return PluginRank(a) < PluginRank(b); });
	if (!target.AddMasters(newMasters, error))
		return fail(error);

	// The target's FormID of a cached record; 0 if the target doesn't have its plugin as master.
	auto targetFormId = [&](FormId formId) -> uint32_t {
		const int index = target.FileIndex(LookupGlobalPluginName(FormIdPlugin(formId)));
		return index < 0 ? 0 : (static_cast<uint32_t>(index) << 24) | FormIdLocal(formId);
	};
	std::unordered_set<std::string> editorIds;
	for (auto& [id, record] : armoCache)
		editorIds.insert(Lower(record.editorId));
	for (auto& [id, record] : armaCache)
		editorIds.insert(Lower(record.editorId));
	for (auto& [id, record] : txstCache)
		editorIds.insert(Lower(record.editorId));
	auto newEditorId = [&](const std::string& suffix) {
		std::string base;
		for (char c : plan.npc->editorId + suffix) {
			if (std::isalnum(static_cast<unsigned char>(c)) || c == '_')
				base += c;
		}
		std::string id = base;
		for (int n = 2; editorIds.count(Lower(id)); ++n)
			id = base + std::to_string(n);
		editorIds.insert(Lower(id));
		return id;
	};
	auto getTargetRecord = [&](const std::string& type, uint32_t formId, esp::Record& out) {
		std::string readError;
		if (formId != 0 && target.GetRecord(type, formId, out, readError))
			return true;
		error = readError.empty() ? targetName + " has no " + type + " record " + HexId(formId) : readError;
		return false;
	};

	// Texture sets
	std::map<uint32_t, std::string> newEditorIds; // target FormID → editor ID of a new record
	for (auto& arma : armaPlans) {
		const int part = arma.texturePart;
		esp::Record txst;
		if (arma.txstInPlace) {
			if (!getTargetRecord("TXST", targetFormId(arma.oldTxst), txst))
				return fail(error);
		}
		else {
			txst.type = "TXST";
			txst.internalVersion = kFormVersion;
			if ((txst.formId = target.NewFormId(error)) == 0)
				return fail(error);
			const std::string editorId = newEditorId("Skin" + arma.parts + "Tex");
			newEditorIds[txst.formId] = editorId;
			SetSubrecord(txst, "EDID", ZString(editorId), kTxstOrder);
			SetSubrecord(txst, "OBND", std::vector<uint8_t>(12, 0), kTxstOrder);
			std::vector<uint8_t> flags(2, 0);
			if (!arma.txstSource.record.type.empty()) {
				for (auto& sr : arma.txstSource.record.subrecords) {
					if (sr.type == "DNAM" && sr.data.size() >= 2)
						flags.assign(sr.data.begin(), sr.data.begin() + 2);
				}
			}
			SetSubrecord(txst, "DNAM", flags, kTxstOrder);
		}
		for (int i = 0; i < 8; ++i) {
			if (change.textures[part][i].empty())
				RemoveSubrecords(txst, kTextureTypes[i]);
			else
				SetSubrecord(txst, kTextureTypes[i], ZString(change.textures[part][i]), kTxstOrder);
		}
		for (auto& sr : txst.subrecords) {
			if (sr.type != "DNAM" || sr.data.size() < 2)
				continue;
			uint16_t flags = 0;
			std::memcpy(&flags, sr.data.data(), 2);
			flags = change.modelSpaceNormals[part] ? (flags | kTxstModelSpaceNormals) : (flags & ~kTxstModelSpaceNormals);
			std::memcpy(sr.data.data(), &flags, 2);
		}
		if (!target.SetRecord(txst, error))
			return fail(error);
		arma.newTxst = txst.formId;
	}

	// ARMAs
	for (auto& arma : armaPlans) {
		esp::Record record;
		if (arma.inPlace) {
			if (!getTargetRecord("ARMA", targetFormId(arma.armaId), record))
				return fail(error);
		}
		else {
			if (!RemapToTarget(arma.source, target, error))
				return fail(error);
			record = arma.source.record;
			if ((record.formId = target.NewFormId(error)) == 0)
				return fail(error);
			const std::string editorId = newEditorId("Skin" + arma.parts);
			newEditorIds[record.formId] = editorId;
			SetSubrecord(record, "EDID", ZString(editorId), kArmaOrder);
		}
		SetSubrecord(record, skinTextureType, U32Bytes(arma.newTxst), kArmaOrder);
		if (!target.SetRecord(record, error))
			return fail(error);
		arma.newArma = record.formId;
	}

	// The skin
	esp::Record armo;
	if (armoInPlace) {
		if (!getTargetRecord("ARMO", targetFormId(plan.armo), armo))
			return fail(error);
		for (auto& sr : armo.subrecords) {
			for (auto& arma : armaPlans) {
				if (sr.type == "MODL" && ReadU32(sr.data) == targetFormId(arma.armaId) && arma.newArma != targetFormId(arma.armaId))
					sr.data = U32Bytes(arma.newArma);
			}
		}
	}
	else {
		if (!RemapToTarget(armoSource, target, error))
			return fail(error);
		armo = armoSource.record;
		for (size_t i = 0; i < replacedModl.size(); ++i)
			armo.subrecords[replacedModl[i]].data = U32Bytes(armaPlans[replacedModlPlan[i]].newArma);
		if ((armo.formId = target.NewFormId(error)) == 0)
			return fail(error);
		const std::string editorId = newEditorId("Skin");
		newEditorIds[armo.formId] = editorId;
		SetSubrecord(armo, "EDID", ZString(editorId), kArmoOrder);
	}
	if (!target.SetRecord(armo, error))
		return fail(error);

	// The NPC
	esp::Record npcRecord;
	const int npcFileIndex = target.FileIndex(plan.npc->plugin);
	const uint32_t npcFormId = (static_cast<uint32_t>(npcFileIndex) << 24) | npc.second;
	if (holdsNpc) {
		if (npcFileIndex < 0 || !getTargetRecord("NPC_", npcFormId, npcRecord))
			return fail(error.empty() ? targetName + " has no record of the NPC" : error);
	}
	else {
		if (!RemapToTarget(npcSource, target, error))
			return fail(error);
		npcRecord = npcSource.record;
		npcRecord.formId = npcFormId;
	}
	SetSubrecord(npcRecord, "WNAM", U32Bytes(armo.formId), kNpcOrder);
	if (!target.SetRecord(npcRecord, error))
		return fail(error);

	if (!create && !BackupFile(targetPath, backupDir, error))
		return fail(error);
	if (!target.Save(targetPath, error))
		return fail(error);
	wxLogMessage("Body textures: saved the skin %s [%s] of NPC %s (%zu ARMAs, %s, %s)",
				 HexId(armo.formId),
				 targetName,
				 NpcKeyText(npc),
				 armaPlans.size(),
				 armoInPlace ? "skin changed in place" : "new skin",
				 holdsNpc ? "NPC record changed" : "NPC record copied");

	// The caches show the saved records; a new plugin goes on top of the load order.
	if (!targetLoaded) {
		targetSlot = static_cast<uint16_t>(espMasters.size() + 1 + dynamicMasters.size());
		dynamicMasters.push_back(targetPath);
		pluginIndexByName[Lower(targetName)] = targetSlot;
	}
	if (create)
		createdPlugins.insert(Lower(targetName));
	auto cacheKey = [&](uint32_t formId) { return EncodeFormId(targetSlot, formId); };
	auto editorIdOf = [&](uint32_t formId, const std::string& old) {
		auto it = newEditorIds.find(formId);
		return it != newEditorIds.end() ? it->second : old;
	};
	CachedArmo newArmo = plan.armoRecord;
	for (auto& arma : armaPlans) {
		CachedTXST txst;
		auto oldTxst = txstCache.find(arma.oldTxst);
		txst.editorId = editorIdOf(arma.newTxst, arma.txstInPlace && oldTxst != txstCache.end() ? oldTxst->second.editorId : std::string());
		for (int i = 0; i < 8; ++i)
			txst.textures[i] = change.textures[arma.texturePart][i];
		txst.sourcePlugin = targetSlot;
		txstCache[cacheKey(arma.newTxst)] = std::move(txst);

		CachedARMA newArma = armaCache.at(arma.armaId);
		newArma.editorId = editorIdOf(arma.newArma, newArma.editorId);
		(plan.female ? newArma.skinTextureFemale : newArma.skinTextureMale) = cacheKey(arma.newTxst);
		newArma.sourcePlugin = targetSlot;
		armaCache[cacheKey(arma.newArma)] = std::move(newArma);
		std::replace(newArmo.armatureIds.begin(), newArmo.armatureIds.end(), arma.armaId, cacheKey(arma.newArma));
	}
	newArmo.editorId = editorIdOf(armo.formId, newArmo.editorId);
	newArmo.sourcePlugin = targetSlot;
	const FormId skin = cacheKey(armo.formId);
	armoCache[skin] = std::move(newArmo);

	auto& winner = npcSkinOverrides[npc];
	winner.remappedWnam = skin;
	winner.sourcePlugin = targetPath;
	npcSkinCache[npc] = skin;
	auto index = npcIndexByKey.find(npc);
	if (index != npcIndexByKey.end()) {
		NPCEntry& entry = npcs[index->second];
		entry.wnamFormId = skin;
		if (std::none_of(entry.overrides.begin(), entry.overrides.end(), [&](const std::pair<std::string, uint32_t>& o) { return Lower(o.first) == Lower(targetName); }))
			entry.overrides.emplace_back(targetName, npcFormId);
	}
	return true;
}

bool LeveledListData::ActivatePlugin(const std::string& pluginName, const std::string& backupDir, std::string& error) {
	auto fail = [&](const std::string& message) {
		error = message;
		wxLogError("Activate plugin: %s", message);
		return false;
	};
	const std::string path = FindSkyrimPluginsTxt(baseDataPath);
	if (path.empty())
		return fail("Plugins.txt not found");
	std::ifstream in(std::filesystem::path(path), std::ios::binary);
	if (!in)
		return fail("can't read " + path);
	const std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	in.close();
	const std::string newline = content.find("\r\n") != std::string::npos ? "\r\n" : "\n";

	std::vector<std::string> lines;
	bool listed = false;
	size_t begin = 0;
	while (begin < content.size()) {
		size_t end = content.find('\n', begin);
		std::string line = content.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		const std::string name = !line.empty() && line.front() == '*' ? line.substr(1) : line;
		if (!line.empty() && line.front() != '#' && Lower(name) == Lower(pluginName)) {
			if (line.front() == '*')
				return true;
			line = "*" + pluginName;
			listed = true;
		}
		lines.push_back(std::move(line));
		begin = end == std::string::npos ? content.size() : end + 1;
	}
	if (!listed)
		lines.push_back("*" + pluginName);

	if (!BackupFile(path, backupDir, error))
		return fail(error);
	const std::filesystem::path temp = std::filesystem::path(path).concat(".tmp");
	{
		std::ofstream out(temp, std::ios::binary | std::ios::trunc);
		for (auto& line : lines)
			out << line << newline;
		if (!out.flush())
			return fail("can't write " + temp.string());
	}
	std::error_code ec;
	std::filesystem::rename(temp, std::filesystem::path(path), ec);
	if (ec)
		return fail("can't replace " + path + ": " + ec.message());

	// The engine load order is built again with the plugin.
	engineLoadOrder.clear();
	enginePluginByName.clear();
	engineLoadOrderBuilt = false;
	wxLogMessage("Activate plugin: %s is active in %s", pluginName, path);
	return true;
}

} // namespace lldata
