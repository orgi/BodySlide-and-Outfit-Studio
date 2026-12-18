/*
 * LeveledListData — editing plugins: an NPC's skin with new texture sets.
 *
 * Rules in docs/leveled-list-viewer.md → Editing plugins.
 */

#include "LeveledListData.h"
#include "../files/ESPEditor.h"
#include "../files/ESPReader.h"

#include <NifFile.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>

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

// Reads the NPC's winning record for a copy in the output plugin, with
// `field` cleared (the editor sets it), and adds the masters the copy needs.
bool ReadNpcCopy(SourceReader& sources,
				 const std::string& winnerPath,
				 const std::string& definingPlugin,
				 uint32_t localId,
				 const char* field,
				 SourceRecord& copy,
				 PluginNames& needed,
				 std::string& error) {
	if (!sources.Read(winnerPath, "NPC_", definingPlugin, localId, copy, error))
		return false;
	for (auto& sr : copy.record.subrecords) {
		if (sr.type == field && sr.data.size() >= 4)
			std::memset(sr.data.data(), 0, 4);
	}
	if (!CollectPlugins(copy, needed, error))
		return false;
	needed.emplace(Lower(definingPlugin), definingPlugin);
	return true;
}

// Writes the NPC's override with `field` set to `value`: the target's own
// record of the NPC changed (`holdsNpc`) or the copy ReadNpcCopy() read.
bool WriteNpcOverride(esp::PluginEditor& target,
					  bool holdsNpc,
					  SourceRecord& copy,
					  const std::string& definingPlugin,
					  uint32_t localId,
					  const char* field,
					  uint32_t value,
					  uint32_t& formId,
					  std::string& error) {
	const int fileIndex = target.FileIndex(definingPlugin);
	if (fileIndex < 0) {
		error = target.FileName() + " lacks the master " + definingPlugin;
		return false;
	}
	formId = (static_cast<uint32_t>(fileIndex) << 24) | (localId & 0x00FFFFFFu);
	esp::Record record;
	if (holdsNpc) {
		if (!target.GetRecord("NPC_", formId, record, error)) {
			if (error.empty())
				error = target.FileName() + " has no record of the NPC " + HexId(formId);
			return false;
		}
	}
	else {
		if (!RemapToTarget(copy, target, error))
			return false;
		record = copy.record;
		record.formId = formId;
	}
	SetSubrecord(record, field, U32Bytes(value), kNpcOrder);
	return target.SetRecord(record, error);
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

bool LeveledListData::OpenOutputPlugin(esp::PluginEditor& target, bool& create, std::string& error) {
	const std::string targetPath = OutputPluginPath();
	if (targetPath.empty()) {
		error = "no output mod is set (File > Output Mod)";
		return false;
	}
	const std::string extension = Lower(std::filesystem::path(outputPluginName).extension().string());
	if (extension != ".esp" && extension != ".esl") {
		error = outputPluginName + ": the output plugin needs the extension .esp or .esl";
		return false;
	}
	std::error_code ec;
	create = !std::filesystem::exists(std::filesystem::path(targetPath), ec);
	if (create) {
		std::filesystem::create_directories(std::filesystem::path(outputModPath), ec);
		if (ec) {
			error = "can't create the output mod folder " + outputModPath + ": " + ec.message();
			return false;
		}
		target.Create(outputPluginName, outputLight);
		return true;
	}
	if (!target.Load(targetPath, error))
		return false;
	if (target.IsLocalized()) {
		error = outputPluginName + " is localized (its texts are in strings files); the editor doesn't write localized plugins";
		return false;
	}
	return true;
}

uint16_t LeveledListData::OutputPluginSlot() {
	uint16_t slot = 0;
	if (FindLoadedPlugin(outputPluginName, slot))
		return slot;
	// A new output plugin goes on top of the load order.
	slot = static_cast<uint16_t>(espMasters.size() + 1 + dynamicMasters.size());
	dynamicMasters.push_back(OutputPluginPath());
	pluginIndexByName[Lower(outputPluginName)] = slot;
	return slot;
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

	info.faceGenNif = FindFaceGenNif(*plan.npc);

	// The records the override copies must be readable.
	SourceReader sources;
	PluginNames masters;
	SourceRecord source;
	std::string error;
	bool ok = sources.Read(GlobalPluginPath(plan.armoRecord.sourcePlugin), "ARMO", LookupGlobalPluginName(FormIdPlugin(plan.armo)), FormIdLocal(plan.armo), source, error) &&
			  CollectPlugins(source, masters, error);
	for (int part = 0; ok && part < 3; ++part) {
		if (plan.armas[part] == 0)
			continue;
		const CachedARMA& arma = armaCache.at(plan.armas[part]);
		ok = sources.Read(GlobalPluginPath(arma.sourcePlugin), "ARMA", LookupGlobalPluginName(FormIdPlugin(plan.armas[part])), FormIdLocal(plan.armas[part]), source, error) &&
			 CollectPlugins(source, masters, error);
	}
	ok = ok && sources.Read(plan.winner.sourcePlugin, "NPC_", plan.npc->plugin, npc.second, source, error) && CollectPlugins(source, masters, error);
	if (!ok) {
		info.error = "the NPC's records can't be copied: " + error;
		wxLogError("Body textures: %s", info.error);
		return info;
	}

	// The output plugin has to hold the NPC's winning record or load after it, so its override wins.
	if (OutputPluginPath().empty())
		info.outputError = "no output mod is set (File > Output Mod)";
	else {
		info.outputHoldsNpc = Lower(outputPluginName) == Lower(plan.winnerName);
		if (!info.outputHoldsNpc && PluginRank(outputPluginName) < PluginRank(plan.winnerName))
			info.outputError = outputPluginName + " loads before " + plan.winnerName + ", which has the NPC's winning record; it has to load after it";
	}
	wxLogMessage("Body textures: NPC %s wears %s; winning record in %s; FaceGen NIF '%s'%s%s",
				 NpcKeyText(npc),
				 info.skinText,
				 info.winnerPlugin,
				 info.faceGenNif,
				 info.outputError.empty() ? "" : "; ",
				 info.outputError);
	return info;
}

bool LeveledListData::SaveNpcSkin(const NpcKey& npc, const NpcSkinChange& change, const std::string& backupDir, std::string& error) {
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

	// The output plugin takes the override; it is created on the first save.
	NpcSkinEditInfo info = GetNpcSkinEditInfo(npc);
	if (!info.error.empty())
		return fail(info.error);
	if (!info.outputError.empty())
		return fail(info.outputError);
	const std::string targetPath = OutputPluginPath();
	const std::string targetName = outputPluginName;
	const bool holdsNpc = info.outputHoldsNpc;
	esp::PluginEditor target;
	bool create = false;
	if (!OpenOutputPlugin(target, create, error))
		return fail(error);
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
	if (!holdsNpc && !ReadNpcCopy(sources, plan.winner.sourcePlugin, plan.npc->plugin, npc.second, "WNAM", npcSource, needed, error))
		return fail(error);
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
	uint32_t npcFormId = 0;
	if (!WriteNpcOverride(target, holdsNpc, npcSource, plan.npc->plugin, npc.second, "WNAM", armo.formId, npcFormId, error))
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
	targetSlot = OutputPluginSlot();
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

std::string LeveledListData::RecordChoiceLabel(FormId formId) const {
	const std::string plugin = LookupGlobalPluginName(FormIdPlugin(formId));
	if (plugin.empty())
		return {};
	if (auto lvli = lvliCache.find(formId); lvli != lvliCache.end())
		return lvli->second.editorId + " [" + plugin + "]";
	if (auto otft = otftCache.find(formId); otft != otftCache.end())
		return otft->second.editorId + " [" + plugin + "]";
	if (auto armo = armoCache.find(formId); armo != armoCache.end()) {
		const CachedArmo& record = armo->second;
		return (record.fullName.empty() ? record.editorId : record.fullName + " (" + record.editorId + ")") + " [" + plugin + "]";
	}
	return {};
}

namespace {
void SortChoices(std::vector<LeveledListData::RecordChoice>& choices) {
	std::sort(choices.begin(), choices.end(), [](const LeveledListData::RecordChoice& a, const LeveledListData::RecordChoice& b) { return Lower(a.label) < Lower(b.label); });
}
} // namespace

std::vector<LeveledListData::RecordChoice> LeveledListData::GetOutfitChoices() const {
	std::vector<RecordChoice> choices;
	auto add = [&](FormId formId, const char* type) {
		std::string label = RecordChoiceLabel(formId);
		if (!label.empty())
			choices.push_back({formId, type, std::move(label)});
	};
	for (auto& [formId, lvli] : lvliCache)
		add(formId, "LVLI");
	for (auto& [formId, otft] : otftCache)
		add(formId, "OTFT");
	SortChoices(choices);
	return choices;
}

namespace {
constexpr uint32_t kHairSlots = (1u << 1) | (1u << 11); // biped slots 31 and 41

bool OnHairSlotsOnly(const CachedArmo& armo) {
	return armo.bodySlotFlags != 0 && (armo.bodySlotFlags & ~kHairSlots) == 0;
}
} // namespace

std::vector<FormId> LeveledListData::HairSlotListArmors(FormId lvli) const {
	std::vector<FormId> armors;
	std::set<FormId> visited;
	bool valid = true;
	std::function<void(FormId)> walk = [&](FormId list) {
		auto entry = lvliCache.find(list);
		if (entry == lvliCache.end() || !visited.insert(list).second) {
			valid = valid && entry != lvliCache.end();
			return;
		}
		for (auto& [ref, level] : entry->second.entries) {
			if (!valid)
				return;
			if (auto armo = armoCache.find(ref); armo != armoCache.end()) {
				if (!OnHairSlotsOnly(armo->second))
					valid = false;
				else if (std::find(armors.begin(), armors.end(), ref) == armors.end())
					armors.push_back(ref);
			}
			else if (lvliCache.count(ref))
				walk(ref);
			else
				valid = false;
		}
	};
	walk(lvli);
	if (!valid)
		armors.clear();
	return armors;
}

std::vector<LeveledListData::RecordChoice> LeveledListData::GetWigChoices() const {
	std::vector<RecordChoice> choices;
	for (auto& [formId, lvli] : lvliCache) {
		std::vector<FormId> members = HairSlotListArmors(formId);
		std::string label = RecordChoiceLabel(formId);
		if (!members.empty() && !label.empty())
			choices.push_back({formId, "LVLI", std::move(label), std::move(members)});
	}
	for (auto& [formId, armo] : armoCache) {
		std::string label = RecordChoiceLabel(formId);
		if (OnHairSlotsOnly(armo) && !label.empty())
			choices.push_back({formId, "ARMO", std::move(label), {}});
	}
	SortChoices(choices);
	return choices;
}

std::vector<FormId> LeveledListData::OutfitItems(FormId clothing) const {
	if (auto outfit = otftCache.find(clothing); outfit != otftCache.end())
		return outfit->second.items;
	return clothing != 0 ? std::vector<FormId>{clothing} : std::vector<FormId>{};
}

OutfitEntry LeveledListData::BuildOutfitFromItems(const std::vector<FormId>& items, const std::string& name) const {
	CachedOTFT otft;
	otft.items = items;
	otft.editorId = name;
	otft.sourcePlugin = outputPluginName;
	int groupCounter = 200000;
	OutfitEntry entry = BuildOutfit(otft, 0, groupCounter);
	entry.name = name;
	return entry;
}

OutfitEntry LeveledListData::BuildOutfitPreview(FormId clothing, FormId wig) const {
	std::vector<FormId> items = OutfitItems(clothing);
	if (wig != 0)
		items.push_back(wig);
	return BuildOutfitFromItems(items, RecordChoiceLabel(clothing) + (wig != 0 ? (clothing != 0 ? " + " : "") + RecordChoiceLabel(wig) : std::string()));
}

bool LeveledListData::SaveNpcOutfit(const std::vector<NpcKey>& keys, FormId clothing, const std::vector<FormId>& wigItems, const std::set<FormId>& dropItems, const std::string& backupDir, OutfitSaveResult& result, std::string& error) {
	result = OutfitSaveResult();
	auto fail = [&](const std::string& message) {
		error = message;
		wxLogError("Outfit: %s", message);
		return false;
	};
	const bool clothingIsOutfit = otftCache.count(clothing) != 0;
	if (clothing != 0 && !clothingIsOutfit && lvliCache.count(clothing) == 0)
		return fail("the clothing " + RecordKeyText(clothing) + " is neither a loaded leveled list nor an outfit");
	for (FormId wig : wigItems) {
		if (lvliCache.count(wig) == 0 && armoCache.count(wig) == 0)
			return fail("the wig " + RecordKeyText(wig) + " is neither a loaded leveled list nor an armor");
	}
	if (keys.empty())
		return fail("no NPC was given");

	// The outfit's items; an outfit that keeps its items and gets no wig is used as it is
	const std::vector<FormId> clothingItems = OutfitItems(clothing);
	std::vector<FormId> items;
	for (FormId item : clothingItems) {
		if (!dropItems.count(item))
			items.push_back(item);
	}
	const bool useOutfit = clothingIsOutfit && wigItems.empty() && items.size() == clothingItems.size();
	items.insert(items.end(), wigItems.begin(), wigItems.end());
	if (items.empty())
		return fail("the outfit would have no items");
	for (FormId item : useOutfit ? std::vector<FormId>{clothing} : items) {
		if (LookupGlobalPluginName(FormIdPlugin(item)).empty())
			return fail("the outfit refers to " + RecordKeyText(item) + ", a record of a plugin that isn't loaded");
	}

	// The NPCs that can take it: the output plugin has to hold their winning record or load after it
	esp::PluginEditor target;
	bool create = false;
	if (!OpenOutputPlugin(target, create, error))
		return fail(error);
	const std::string targetPath = OutputPluginPath();
	const size_t outputRank = PluginRank(outputPluginName);
	struct NpcTarget {
		NpcKey key;
		const NPCEntry* npc = nullptr;
		bool holdsNpc = false;
		SourceRecord copy;
	};
	std::vector<NpcTarget> targets;
	SourceReader sources;
	PluginNames needed;
	for (const NpcKey& key : keys) {
		const NPCEntry* npc = FindNpc(key);
		auto winner = npcSkinOverrides.find(key);
		const std::string name = npc ? npc->displayName : NpcKeyText(key);
		if (!npc || winner == npcSkinOverrides.end()) {
			result.skipped.push_back(name + ": isn't loaded");
			continue;
		}
		if (winner->second.inventoryFromTemplate) {
			result.skipped.push_back(name + ": takes its inventory and outfit from its template");
			continue;
		}
		const std::string winnerName = FileNameOf(winner->second.sourcePlugin);
		NpcTarget npcTarget;
		npcTarget.key = key;
		npcTarget.npc = npc;
		npcTarget.holdsNpc = Lower(winnerName) == Lower(outputPluginName);
		if (!npcTarget.holdsNpc && outputRank < PluginRank(winnerName)) {
			result.skipped.push_back(name + ": " + outputPluginName + " loads before " + winnerName + ", which has the NPC's winning record");
			continue;
		}
		std::string readError;
		if (!npcTarget.holdsNpc && !ReadNpcCopy(sources, winner->second.sourcePlugin, npc->plugin, key.second, "DOFT", npcTarget.copy, needed, readError)) {
			result.skipped.push_back(name + ": " + readError);
			continue;
		}
		targets.push_back(std::move(npcTarget));
	}
	for (auto& reason : result.skipped)
		wxLogWarning("Outfit: skipped %s", reason);
	if (targets.empty())
		return fail("none of the NPCs can take the outfit" + (result.skipped.empty() ? std::string() : " (" + result.skipped.front() + ")"));

	for (FormId item : useOutfit ? std::vector<FormId>{clothing} : items) {
		const std::string plugin = LookupGlobalPluginName(FormIdPlugin(item));
		needed.emplace(Lower(plugin), plugin);
	}
	needed.erase(Lower(outputPluginName));
	std::vector<std::string> newMasters;
	for (auto& [lower, name] : needed)
		newMasters.push_back(name);
	std::sort(newMasters.begin(), newMasters.end(), [&](const std::string& a, const std::string& b) { return PluginRank(a) < PluginRank(b); });
	if (!target.AddMasters(newMasters, error))
		return fail(error);
	auto targetFormId = [&](FormId formId) -> uint32_t {
		const int index = target.FileIndex(LookupGlobalPluginName(FormIdPlugin(formId)));
		return index < 0 ? 0 : (static_cast<uint32_t>(index) << 24) | FormIdLocal(formId);
	};

	// The outfit: the chosen one, an equal one of the output plugin, or a new one
	uint16_t targetSlot = 0;
	const bool targetLoaded = !create && FindLoadedPlugin(outputPluginName, targetSlot);
	uint32_t outfitFormId = 0;
	FormId outfitId = 0;
	std::string outfitEditorId;
	if (useOutfit) {
		outfitFormId = targetFormId(clothing);
		outfitId = clothing;
	}
	else {
		for (auto& [formId, otft] : otftCache) {
			if (targetLoaded && FormIdPlugin(formId) == targetSlot && otft.items == items) {
				outfitFormId = targetFormId(formId);
				outfitId = formId;
				break;
			}
		}
		if (outfitFormId == 0) {
			std::unordered_set<std::string> editorIds;
			for (auto& [formId, otft] : otftCache)
				editorIds.insert(Lower(otft.editorId));
			std::string base;
			const std::string clothingName = clothing == 0 ? std::string("Wig") : clothingIsOutfit ? otftCache.at(clothing).editorId : lvliCache.at(clothing).editorId;
			const std::string wanted = targets.size() == 1 ? targets.front().npc->editorId + "Outfit" : "Outfit" + clothingName;
			for (char c : wanted) {
				if (std::isalnum(static_cast<unsigned char>(c)) || c == '_')
					base += c;
			}
			outfitEditorId = base;
			for (int n = 2; editorIds.count(Lower(outfitEditorId)); ++n)
				outfitEditorId = base + std::to_string(n);
			esp::Record otft;
			otft.type = "OTFT";
			otft.internalVersion = kFormVersion;
			if ((otft.formId = target.NewFormId(error)) == 0)
				return fail(error);
			SetSubrecord(otft, "EDID", ZString(outfitEditorId), {"EDID", "INAM"});
			std::vector<uint8_t> inam;
			for (FormId item : items) {
				const uint32_t value = targetFormId(item);
				inam.insert(inam.end(), reinterpret_cast<const uint8_t*>(&value), reinterpret_cast<const uint8_t*>(&value) + 4);
			}
			SetSubrecord(otft, "INAM", inam, {"EDID", "INAM"});
			if (!target.SetRecord(otft, error))
				return fail(error);
			outfitFormId = otft.formId;
		}
	}

	// The NPCs' overrides
	std::vector<uint32_t> npcFormIds;
	for (auto& npcTarget : targets) {
		uint32_t formId = 0;
		if (!WriteNpcOverride(target, npcTarget.holdsNpc, npcTarget.copy, npcTarget.npc->plugin, npcTarget.key.second, "DOFT", outfitFormId, formId, error))
			return fail(npcTarget.npc->displayName + ": " + error);
		npcFormIds.push_back(formId);
	}

	if (!create && !BackupFile(targetPath, backupDir, error))
		return fail(error);
	if (!target.Save(targetPath, error))
		return fail(error);
	wxLogMessage("Outfit: %zu NPCs get the outfit %s [%s] (%s); %zu skipped",
				 targets.size(),
				 HexId(outfitFormId),
				 outputPluginName,
				 useOutfit ? "the chosen outfit" : outfitEditorId.empty() ? "an equal outfit of the output plugin" : "new outfit " + outfitEditorId,
				 result.skipped.size());

	// The caches show the saved records
	targetSlot = OutputPluginSlot();
	if (outfitId == 0) {
		outfitId = EncodeFormId(targetSlot, outfitFormId);
		CachedOTFT otft;
		otft.editorId = outfitEditorId;
		otft.items = items;
		otft.sourcePlugin = outputPluginName;
		otftCache[outfitId] = std::move(otft);
	}
	for (size_t i = 0; i < targets.size(); ++i) {
		const NpcKey& key = targets[i].key;
		npcSkinOverrides[key].sourcePlugin = targetPath;
		npcOutfitCache.erase(key);
		auto index = npcIndexByKey.find(key);
		if (index == npcIndexByKey.end())
			continue;
		NPCEntry& entry = npcs[index->second];
		entry.defaultOutfitFormId = outfitId;
		entry.defaultOutfitFormIdRaw = outfitFormId;
		entry.defaultOutfitSourcePlugin = outputPluginName;
		if (std::none_of(entry.overrides.begin(), entry.overrides.end(), [&](const std::pair<std::string, uint32_t>& o) { return Lower(o.first) == Lower(outputPluginName); }))
			entry.overrides.emplace_back(outputPluginName, npcFormIds[i]);
	}
	result.changed = targets.size();
	return true;
}

bool LeveledListData::SaveNpcFaceGen(const NpcKey& npc, const std::map<std::string, std::string>& replacements, const std::string& backupDir, std::string& error) {
	auto fail = [&](const std::string& message) {
		error = message;
		wxLogError("FaceGen: %s", message);
		return false;
	};
	const NPCEntry* entry = FindNpc(npc);
	if (!entry)
		return fail("the NPC " + NpcKeyText(npc) + " isn't loaded");
	if (outputModPath.empty())
		return fail("no output mod is set (File > Output Mod)");
	const std::string source = FindFaceGenNif(*entry);
	if (source.empty())
		return fail(entry->editorId + " has no FaceGen NIF");
	std::vector<char> bytes;
	if (!ReadGameFile(source, bytes))
		return fail("can't read " + source);
	nifly::NifFile nif;
	std::istringstream stream(std::string(bytes.begin(), bytes.end()), std::ios::binary);
	if (nif.Load(stream) != 0)
		return fail("can't load " + source);

	// The textures of the head's skin: the shapes with the FaceTint shader
	auto txstKey = [](std::string path) {
		std::replace(path.begin(), path.end(), '/', '\\');
		while (!path.empty() && path.front() == '\\')
			path.erase(path.begin());
		path = Lower(path);
		if (path.rfind("textures\\", 0) == 0)
			path.erase(0, 9);
		return path;
	};
	int replaced = 0;
	for (nifly::NiShape* shape : nif.GetShapes()) {
		nifly::NiShader* shader = nif.GetShader(shape);
		if (!shader || shader->bslspShaderType != nifly::BSLSP_FACE)
			continue;
		for (uint32_t slot = 0; slot < 10; ++slot) {
			std::string path;
			nif.GetTextureSlot(shape, path, slot);
			if (path.empty())
				continue;
			auto replacement = replacements.find(txstKey(path));
			if (replacement == replacements.end())
				continue;
			// The new path keeps the way the NIF writes paths (with or without the textures folder).
			std::string lower = Lower(path);
			std::replace(lower.begin(), lower.end(), '/', '\\');
			std::string value = lower.rfind("textures\\", 0) == 0 ? "textures\\" + replacement->second : replacement->second;
			nif.SetTextureSlot(shape, value, slot);
			++replaced;
		}
	}
	if (replaced == 0)
		return fail("the head of " + source + " has none of the textures to replace");

	// The game reads the FaceGen NIF of the plugin that defines the NPC.
	char id[16];
	std::snprintf(id, sizeof(id), "%08X", npc.second);
	const std::filesystem::path target = std::filesystem::path(outputModPath + "meshes/actors/character/FaceGenData/FaceGeom/" + entry->plugin + "/" + id + ".nif");
	std::error_code ec;
	std::filesystem::create_directories(target.parent_path(), ec);
	if (ec)
		return fail("can't create " + target.parent_path().string() + ": " + ec.message());
	if (std::filesystem::exists(target, ec) && !BackupFile(target.string(), backupDir, error))
		return fail(error);
	if (nif.Save(target) != 0)
		return fail("can't write " + target.string());
	wxLogMessage("FaceGen: wrote %s from %s with %d textures replaced", target.string(), source, replaced);
	return true;
}

} // namespace lldata
