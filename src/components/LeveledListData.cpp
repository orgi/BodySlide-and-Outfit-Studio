/*
 * LeveledListData — resolves ESP records into browseable outfit data.
 */

#include "LeveledListData.h"
#include "../../lib/FSEngine/FSEngine.h"
#include "../../lib/FSEngine/FSManager.h"
#include "../files/ESPReader.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <climits>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <tuple>
#include <unordered_set>

#include <wx/dir.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/utils.h>

namespace lldata {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static std::string ToLower(const std::string& s) {
	std::string out = s;
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return std::tolower(c); });
	return out;
}

// True for a master file of the game by its name: .esm or .esl.
static bool IsMasterFileName(const std::string& plugin) {
	const std::string lower = ToLower(plugin);
	return lower.size() > 4 && (lower.compare(lower.size() - 4, 4, ".esm") == 0 || lower.compare(lower.size() - 4, 4, ".esl") == 0);
}

static std::vector<int> DecodeBodySlots(uint32_t flags) {
	std::vector<int> slots;
	for (int bit = 0; bit < 32; ++bit) {
		if (flags & (1u << bit))
			slots.push_back(30 + bit);
	}
	return slots;
}

/// Normalize a NIF path: backslash → forward slash, ensure meshes/ prefix.
static std::string NormalizeMeshPath(const std::string& path) {
	if (path.empty())
		return {};

	std::string p = path;
	std::replace(p.begin(), p.end(), '\\', '/');

	// Strip leading slashes
	while (!p.empty() && p[0] == '/')
		p = p.substr(1);

	// Ensure meshes/ prefix
	std::string lower = ToLower(p);
	auto meshesPos = lower.find("meshes/");
	if (meshesPos != std::string::npos && meshesPos > 0) {
		p = p.substr(meshesPos);
	}
	else if (meshesPos == std::string::npos) {
		p = "meshes/" + p;
	}

	return p;
}

static std::string FormIdToString(uint32_t fid) {
	char buf[12];
	snprintf(buf, sizeof(buf), "%08X", fid);
	return buf;
}

/// Extract directory from filepath.
static std::string DirectoryOf(const std::string& filepath) {
	auto pos = filepath.find_last_of("/\\");
	if (pos != std::string::npos)
		return filepath.substr(0, pos + 1);
	return "";
}

/// The NPC of an NPC_ record of the plugin at `pluginPath` with these masters:
/// the record's file index names the plugin that defines the NPC.
static NpcKey NpcKeyOf(uint32_t formId, const std::vector<std::string>& masters, const std::string& pluginPath) {
	size_t fileIndex = formId >> 24;
	if (fileIndex < masters.size())
		return {ToLower(masters[fileIndex]), formId & 0x00FFFFFFu};
	return {ToLower(pluginPath.substr(pluginPath.find_last_of("/\\") + 1)), formId & 0x00FFFFFFu};
}

std::string NpcKeyText(const NpcKey& key) {
	if (key.first.empty())
		return {};
	char id[16];
	std::snprintf(id, sizeof(id), "0x%06X~", key.second);
	return id + key.first;
}

NpcKey ParseNpcKey(const std::string& text) {
	size_t sep = text.find('~');
	if (sep == std::string::npos || sep + 1 == text.size())
		return {};
	size_t begin = text.compare(0, 2, "0x") == 0 ? 2 : 0;
	uint32_t id = 0;
	auto [end, ec] = std::from_chars(text.data() + begin, text.data() + sep, id, 16);
	if (ec != std::errc() || end != text.data() + sep || id > 0x00FFFFFFu)
		return {};
	return {ToLower(text.substr(sep + 1)), id};
}

NpcKey NPCEntry::Key() const {
	return {ToLower(plugin), static_cast<uint32_t>(formId & 0x00FFFFFFu)};
}

const NPCEntry* LeveledListData::FindNpc(const NpcKey& key) const {
	auto it = npcIndexByKey.find(key);
	return it != npcIndexByKey.end() ? &npcs[it->second] : nullptr;
}

void LeveledListData::IndexNpcs() {
	npcIndexByKey.clear();
	for (size_t i = 0; i < npcs.size(); ++i)
		npcIndexByKey.emplace(npcs[i].Key(), i);
}

/// Recursive helper: resolve components[idx..] starting from currentDir.
/// Tries exact match first, then all other case-insensitive matches (handles
/// duplicate dirs like Clothes/ and clothes/ on a case-sensitive filesystem).
static std::string ResolveCaseInsensitiveImpl(const wxString& currentDir, const std::vector<std::string>& components, size_t idx, bool folder) {
	if (idx >= components.size())
		return {};

	wxString target = wxString::FromUTF8(components[idx]);
	wxString targetLower = target.Lower();
	bool isLast = (idx == components.size() - 1);

	// Try exact match first (fast path)
	wxString exact = currentDir + target;
	if (isLast) {
		if (folder ? wxFileName::DirExists(exact) : wxFileName::FileExists(exact))
			return exact.ToStdString();
	}
	else {
		if (wxFileName::DirExists(exact)) {
			std::string result = ResolveCaseInsensitiveImpl(exact + "/", components, idx + 1, folder);
			if (!result.empty())
				return result;
			// exact dir exists but path didn't resolve — fall through to try other case variants
		}
	}

	// Case-insensitive scan — try ALL matches (handles duplicates like Clothes/clothes)
	wxDir dir(currentDir);
	if (!dir.IsOpened())
		return {};

	wxString entry;
	bool hasEntry = dir.GetFirst(&entry, wxEmptyString, wxDIR_FILES | wxDIR_DIRS | wxDIR_HIDDEN);
	while (hasEntry) {
		if (entry.Lower() == targetLower && entry != target) { // skip exact (already tried)
			wxString candidate = currentDir + entry;
			if (isLast) {
				if (folder ? wxFileName::DirExists(candidate) : wxFileName::FileExists(candidate))
					return candidate.ToStdString();
			}
			else {
				if (wxFileName::DirExists(candidate)) {
					std::string result = ResolveCaseInsensitiveImpl(candidate + "/", components, idx + 1, folder);
					if (!result.empty())
						return result;
				}
			}
		}
		hasEntry = dir.GetNext(&entry);
	}

	return {};
}

// Splits a relative path into its components and resolves them below baseDir.
static std::string ResolveCaseInsensitivePath(const std::string& baseDir, const std::string& relativePath, bool folder) {
	if (baseDir.empty() || relativePath.empty())
		return {};

	// Split relative path into components
	std::vector<std::string> components;
	std::string remaining = relativePath;
	std::replace(remaining.begin(), remaining.end(), '\\', '/');
	size_t pos = 0;
	while ((pos = remaining.find('/')) != std::string::npos) {
		std::string comp = remaining.substr(0, pos);
		if (!comp.empty())
			components.push_back(comp);
		remaining = remaining.substr(pos + 1);
	}
	if (!remaining.empty())
		components.push_back(remaining);

	wxString base = wxString::FromUTF8(baseDir);
	if (!base.EndsWith("/") && !base.EndsWith("\\"))
		base += "/";

	return ResolveCaseInsensitiveImpl(base, components, 0, folder);
}

std::string LeveledListData::ResolveCaseInsensitive(const std::string& baseDir, const std::string& relativePath) {
	return ResolveCaseInsensitivePath(baseDir, relativePath, false);
}

std::string LeveledListData::ResolveCaseInsensitiveFolder(const std::string& baseDir, const std::string& relativePath) {
	return ResolveCaseInsensitivePath(baseDir, relativePath, true);
}

// ---------------------------------------------------------------------------
// Load a plugin's .STRINGS file from BSA archives. Used when the game ships
// strings only in Skyrim - Interface.bsa / Patch.bsa (the default on English
// installs — there are no loose .STRINGS files on disk).
// Returns an empty map on failure.
// ---------------------------------------------------------------------------
std::unordered_map<uint32_t, std::string> LoadStringsFromBSA(const std::string& pluginFilename) {
	// pluginFilename like "Skyrim.esm" → base "Skyrim"
	std::string base = pluginFilename;
	auto dot = base.find_last_of('.');
	if (dot != std::string::npos)
		base = base.substr(0, dot);

	static const char* langs[] = {"English", "French", "German", "Italian", "Spanish", "Polish", "Russian", nullptr};
	for (int i = 0; langs[i]; ++i) {
		std::string relPath = "strings/" + base + "_" + langs[i] + ".strings";
		for (FSArchiveFile* archive : FSManager::archiveList()) {
			if (!archive)
				continue;
			if (!archive->hasFile(relPath))
				continue;
			wxMemoryBuffer buf;
			if (!archive->fileContents(relPath, buf))
				continue;
			return esp::ESPReader::ParseStringsBuffer(reinterpret_cast<const uint8_t*>(buf.GetData()),
													  buf.GetDataLen(),
													  /*lengthPrefixed*/ false);
		}
	}
	return {};
}

// ---------------------------------------------------------------------------
// NPC list — built from the NPC_ records the plugin loads read
// ---------------------------------------------------------------------------

size_t LeveledListData::PluginRank(const std::string& pluginName) {
	GetEngineLoadOrder();
	auto it = enginePluginByName.find(ToLower(pluginName));
	return it != enginePluginByName.end() ? it->second : engineLoadOrder.size();
}

bool LeveledListData::FindLoadedPlugin(const std::string& pluginName, uint16_t& globalIdx) const {
	auto it = pluginIndexByName.find(ToLower(pluginName));
	if (it == pluginIndexByName.end())
		return false;
	globalIdx = it->second;
	return true;
}

std::string LeveledListData::PluginPath(const std::string& pluginName) const {
	if (pluginName.empty())
		return {};
	if (!outputModPath.empty()) {
		std::string path = ResolveCaseInsensitive(outputModPath, pluginName);
		if (!path.empty())
			return path;
	}
	if (baseDataPath.empty())
		return {};
	return ResolveCaseInsensitive(baseDataPath, pluginName);
}

void LeveledListData::SetOutputMod(const std::string& folder, const std::string& pluginName, bool light) {
	outputModPath = folder;
	if (!outputModPath.empty() && outputModPath.back() != '/' && outputModPath.back() != '\\')
		outputModPath += '/';
	outputPluginName = pluginName;
	outputLight = light;
}

std::string LeveledListData::OutputPluginPath() const {
	return outputModPath.empty() || outputPluginName.empty() ? std::string() : outputModPath + outputPluginName;
}

std::string LeveledListData::ResolveLooseFile(const std::string& relativePath) const {
	for (const std::string* base : {&outputModPath, &baseDataPath}) {
		if (base->empty())
			continue;
		std::string path = *base + relativePath;
		if (wxFileName::FileExists(wxString::FromUTF8(path)))
			return path;
		path = ResolveCaseInsensitive(*base, relativePath);
		if (!path.empty())
			return path;
	}
	return {};
}

void LeveledListData::LoadOutputPlugin() {
	const std::string path = OutputPluginPath();
	if (path.empty() || !wxFileName::FileExists(wxString::FromUTF8(path)))
		return;
	uint16_t globalIdx = 0;
	if (FindLoadedPlugin(outputPluginName, globalIdx))
		return; // the load order has it
	wxLogMessage("LeveledListData: the output plugin %s is not in the active load order; it is loaded after it", outputPluginName);
	EnsureDynamicMaster(path, /*masterLoadDepth*/ 0, /*noClobber*/ false);
}

std::string LeveledListData::FindFaceGenNif(const NPCEntry& npc) const {
	auto faceGenPath = [](const std::string& plugin, uint32_t formId) {
		char id[16];
		std::snprintf(id, sizeof(id), "%08X", formId & 0x00FFFFFFu);
		return "meshes/actors/character/FaceGenData/FaceGeom/" + plugin + "/" + id + ".nif";
	};
	const std::string native = faceGenPath(npc.plugin, static_cast<uint32_t>(npc.formId));
	if (!ResolveNifPath(native).empty())
		return native;
	// Override plugins, the latest first: the Creation Kit writes FaceGen under the plugin that changed the face.
	for (auto it = npc.overrides.rbegin(); it != npc.overrides.rend(); ++it) {
		if (it->first == npc.plugin)
			continue;
		const std::string path = faceGenPath(it->first, it->second);
		if (!ResolveNifPath(path).empty())
			return path;
	}
	return {};
}

template<typename Remap>
void LeveledListData::CollectNpcRecords(const esp::ESPReader& reader, const std::string& filepath, Remap remap) {
	const std::string pluginName = filepath.substr(filepath.find_last_of("/\\") + 1);
	const size_t rank = PluginRank(pluginName);
	for (auto& npc : reader.GetNPCs()) {
		NpcRecordInfo info;
		info.rank = rank;
		info.plugin = pluginName;
		info.path = filepath;
		info.rawFormId = npc.formId;
		info.editorId = npc.editorId;
		// An unresolved localized name reads as "[...]".
		if (!npc.fullName.empty() && npc.fullName[0] != '[')
			info.fullName = npc.fullName;
		info.isFemale = npc.isFemale;
		info.hasQnam = npc.hasQnam;
		info.qnam[0] = npc.qnamR;
		info.qnam[1] = npc.qnamG;
		info.qnam[2] = npc.qnamB;
		info.wnam = npc.wnamFormId != 0 ? remap(npc.wnamFormId) : 0;
		info.race = npc.raceFormId != 0 ? remap(npc.raceFormId) : 0;
		info.doftRaw = npc.defaultOutfitFormId;
		info.doft = npc.defaultOutfitFormId != 0 ? remap(npc.defaultOutfitFormId) : 0;
		info.traitsFromTemplate = npc.templateFormId != 0 && (npc.templateFlags & 0x0001) != 0;
		info.inventoryFromTemplate = npc.templateFormId != 0 && (npc.templateFlags & 0x0100) != 0;

		auto& records = npcRecords[NpcKeyOf(npc.formId, reader.GetMasters(), filepath)];
		auto same = std::find_if(records.begin(), records.end(), [&](const NpcRecordInfo& r) { return ToLower(r.plugin) == ToLower(pluginName); });
		if (same != records.end())
			*same = std::move(info);
		else
			records.push_back(std::move(info));
	}
}

void LeveledListData::BuildNpcList() {
	npcs.clear();
	npcSkinOverrides.clear();
	npcOutfitCache.clear();

	auto clamp8 = [](float v) -> uint8_t { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };

	size_t undefined = 0;
	for (auto& [key, records] : npcRecords) {
		std::stable_sort(records.begin(), records.end(), [](const NpcRecordInfo& a, const NpcRecordInfo& b) { return a.rank < b.rank; });
		auto native = std::find_if(records.begin(), records.end(), [&](const NpcRecordInfo& r) { return ToLower(r.plugin) == key.first; });
		if (native == records.end()) {
			// Overrides of an NPC whose plugin isn't loaded.
			++undefined;
			continue;
		}
		const NpcRecordInfo& winner = records.back();

		NPCEntry entry;
		entry.editorId = native->editorId;
		entry.fullName = winner.fullName;
		// Overrides written by the Creation Kit can lack the editor ID and the name.
		for (auto it = records.rbegin(); it != records.rend(); ++it) {
			if (entry.editorId.empty())
				entry.editorId = it->editorId;
			if (entry.fullName.empty())
				entry.fullName = it->fullName;
		}
		if (entry.editorId.empty())
			continue;
		entry.formId = native->rawFormId;
		entry.plugin = native->plugin;
		entry.wnamFormId = winner.wnam;
		entry.isFemale = winner.isFemale;
		if (winner.hasQnam) {
			entry.tintR = clamp8(winner.qnam[0]);
			entry.tintG = clamp8(winner.qnam[1]);
			entry.tintB = clamp8(winner.qnam[2]);
			entry.hasTint = true;
		}
		for (auto& r : records)
			entry.overrides.emplace_back(r.plugin, r.rawFormId);
		if (winner.doftRaw != 0) {
			entry.defaultOutfitFormIdRaw = winner.doftRaw;
			entry.defaultOutfitSourcePlugin = winner.plugin;
			entry.defaultOutfitFormId = FormIdPlugin(winner.doft) < kUnmappedSlotBase ? winner.doft : 0;
		}
		if (auto race = raceCache.find(winner.race); race != raceCache.end())
			entry.raceEditorId = race->second.editorId;

		// Display: "In-game Name (<plugin>, EditorID)"; the editor ID alone when the NPC has no name.
		const std::string& shownName = !entry.fullName.empty() ? entry.fullName : entry.editorId;
		entry.displayName = shownName + " (" + entry.plugin + ", " + entry.editorId + ")";

		npcSkinOverrides[key] = {winner.wnam, winner.race, winner.path, winner.traitsFromTemplate, winner.inventoryFromTemplate};
		npcs.push_back(std::move(entry));
	}

	std::sort(npcs.begin(), npcs.end(), [](const NPCEntry& a, const NPCEntry& b) { return a.displayName < b.displayName; });
	IndexNpcs();

	wxLogMessage("LeveledListData: %zu NPCs from %zu NPC_ records", npcs.size(), npcRecords.size());
	if (undefined > 0)
		wxLogWarning("LeveledListData: %zu NPCs have overrides but their defining plugin isn't loaded; they are not listed", undefined);
}

// ---------------------------------------------------------------------------
// LoadRecordsFromESP — load records from a single file into caches
// ---------------------------------------------------------------------------

void LeveledListData::LoadRecordsFromESP(const std::string& filepath, const std::set<std::string>& types, uint16_t globalPluginIdx, int masterLoadDepth, bool noClobber) {
	esp::ESPReader reader;
	if (!reader.Load(filepath, types)) {
		wxLogError("LeveledListData: Failed to load %s", filepath);
		return;
	}
	// Localized plugins of the base game keep their strings in the archives.
	if (reader.IsLocalized() && reader.GetStringTable().empty()) {
		auto table = LoadStringsFromBSA(reader.GetFilename());
		if (table.empty())
			wxLogWarning("LeveledListData: %s is localized and has no .STRINGS file (loose or in an archive); its names are empty", reader.GetFilename());
		reader.SetStringTable(std::move(table));
	}
	CacheEngineRecords(reader);

	// Build FormID remapping table.
	// This file's own records have top byte == len(its masters) → remap to globalPluginIdx.
	// Its masters' records need to be remapped to the main ESP's master indices.
	uint8_t selfIndex = static_cast<uint8_t>(reader.GetMasters().size());
	auto& fileMasters = reader.GetMasters();

	// Build a map: this file's master index (0..255, plugin-local) → resolved
	// 16-bit globalPluginIdx used in cache keys: the main ESP's masters, the
	// main ESP and the dynamic masters, matched case-insensitive by filename.
	// Without the dynamic masters, an OTFT that mixes references to mapped
	// and unmapped masters loses the unmapped entries silently.
	std::unordered_map<uint8_t, uint16_t> masterRemap;
	for (size_t fi = 0; fi < fileMasters.size(); ++fi) {
		uint16_t globalIdx = 0;
		if (FindLoadedPlugin(fileMasters[fi], globalIdx))
			masterRemap[static_cast<uint8_t>(fi)] = globalIdx;
	}

	// NB: We intentionally do not lazy-load this file's master plugins here.
	// Doing so during the main load path would recursively pull in entire
	// dependency chains (e.g. the user-opened combined ESP declares ~200+
	// masters), exhausting plugin slots before any override-only plugin can be
	// loaded. Scoped master expansion happens in
	// LoadAllActivePlugins instead, only for plugins that
	// actually own overrides we want to surface.
	(void)masterLoadDepth;

	auto remapFid = [&](uint32_t fid) -> FormId {
		uint8_t topByte = (fid >> 24) & 0xFF;
		uint32_t baseId = fid & 0x00FFFFFF;
		if (topByte == selfIndex) {
			return EncodeFormId(globalPluginIdx, baseId);
		}
		auto it = masterRemap.find(topByte);
		if (it != masterRemap.end()) {
			return EncodeFormId(it->second, baseId);
		}
		// Unmapped: encode in the loaded file's own master-local space so the
		// raw bytes survive round-tripping, but in a slot that cannot collide
		// with any allocated globalPluginIdx: kUnmappedSlotBase | raw top byte.
		// This lets diagnostic logs identify such entries while keeping the
		// FormId unique.
		uint16_t synthSlot = static_cast<uint16_t>(kUnmappedSlotBase | topByte);
		return EncodeFormId(synthSlot, baseId);
	};

	wxLogMessage("LeveledListData: Loaded %s (globalPluginIdx=%u, selfIndex=%d, %zu ARMOs, %zu ARMAs, %zu TXSTs, %zu OTFTs, %zu LVLIs, %zu RACEs, %zu NPCs)",
				 wxString(filepath),
				 static_cast<unsigned>(globalPluginIdx),
				 selfIndex,
				 reader.GetArmors().size(),
				 reader.GetArmorAddons().size(),
				 reader.GetTextureSets().size(),
				 reader.GetOutfits().size(),
				 reader.GetLeveledItems().size(),
				 reader.GetRaces().size(),
				 reader.GetNPCs().size());

	// Cache ARMO records. Overwrite: in Bethesda load order, later masters
	// override earlier ones for the same (remapped) FormID.
	for (auto& ar : reader.GetArmors()) {
		FormId remappedId = remapFid(ar.formId);
		CachedArmo ca;
		ca.fullName = ar.fullName;
		ca.editorId = ar.editorId;
		ca.armorType = ar.armorType;
		ca.bodySlotFlags = ar.bodySlotFlags;
		ca.modelFemale = ar.modelFemale;
		ca.modelMale = ar.modelMale;
		ca.templateId = ar.templateId.has_value() ? remapFid(ar.templateId.value()) : 0;
		// Remap armature IDs
		for (uint32_t aid : ar.armatureIds)
			ca.armatureIds.push_back(remapFid(aid));
		ca.sourcePlugin = globalPluginIdx;
		// Keep main-ESP-cached ARMO records authoritative. Many override
		// plugins re-state an ARMO only to tweak keywords/enchantments and
		// omit MOD2/MOD4 — letting them clobber would strip the model path
		// and the previewer would render nothing for that piece. OTFT/LVLI
		// records intentionally remain overridable so load-order edits to
		// outfit lists (e.g. MoLLi Clothing) take effect.
		if (mainEspLoaded && mainEspArmoIds.count(remappedId))
			continue;
		if (noClobber && armoCache.count(remappedId))
			continue; // dependency-fill load — keep the already-cached winner
		armoCache[remappedId] = std::move(ca);
	}

	// Cache ARMA records. Overwrite (later master wins).
	for (auto& aa : reader.GetArmorAddons()) {
		FormId remappedId = remapFid(aa.formId);
		CachedARMA cam;
		cam.editorId = aa.editorId;
		cam.modelMale = aa.modelMale;
		cam.modelFemale = aa.modelFemale;
		cam.bodySlotFlags = aa.bodySlotFlags;
		cam.priorityMale = aa.priorityMale;
		cam.priorityFemale = aa.priorityFemale;
		cam.raceFormId = aa.raceId != 0 ? remapFid(aa.raceId) : 0;
		cam.skinTextureMale = aa.skinTextureMale != 0 ? remapFid(aa.skinTextureMale) : 0;
		cam.skinTextureFemale = aa.skinTextureFemale != 0 ? remapFid(aa.skinTextureFemale) : 0;
		for (uint32_t r : aa.additionalRaces) {
			if (r != 0)
				cam.additionalRaceFormIds.push_back(remapFid(r));
		}
		for (auto& at : aa.altTexFemale) {
			CachedAlternateTexture cat;
			cat.shapeName = at.shapeName;
			cat.txstFormId = remapFid(at.texSetFormId);
			cat.index3D = at.index3D;
			cam.altTexFemale.push_back(std::move(cat));
		}
		for (auto& at : aa.altTexMale) {
			CachedAlternateTexture cat;
			cat.shapeName = at.shapeName;
			cat.txstFormId = remapFid(at.texSetFormId);
			cat.index3D = at.index3D;
			cam.altTexMale.push_back(std::move(cat));
		}
		cam.sourcePlugin = globalPluginIdx;
		if (mainEspLoaded && mainEspArmaIds.count(remappedId))
			continue;
		if (noClobber && armaCache.count(remappedId))
			continue;
		armaCache[remappedId] = std::move(cam);
	}

	// Cache TXST records. Overwrite (later master wins).
	for (auto& ts : reader.GetTextureSets()) {
		FormId remappedId = remapFid(ts.formId);
		CachedTXST ct;
		ct.editorId = ts.editorId;
		for (int i = 0; i < 8; ++i)
			ct.textures[i] = ts.textures[i];
		ct.sourcePlugin = globalPluginIdx;
		if (mainEspLoaded && mainEspTxstIds.count(remappedId))
			continue;
		if (noClobber && txstCache.count(remappedId))
			continue;
		txstCache[remappedId] = std::move(ct);
	}

	// Cache NPC_ WNAM references (NPC → remapped WNAM FormID).
	// Always overwrite: later masters/plugins take priority.
	for (auto& npc : reader.GetNPCs()) {
		if (npc.wnamFormId == 0)
			continue;
		NpcKey key = NpcKeyOf(npc.formId, fileMasters, filepath);
		if (noClobber && npcSkinCache.count(key))
			continue;
		npcSkinCache[key] = remapFid(npc.wnamFormId);
	}

	// Cache RACE records (remapped FormID → race info). Overwrite (later master wins).
	// raceByEditorId is keyed by editor id; overwrite it too so it tracks the same winner.
	for (auto& r : reader.GetRaces()) {
		FormId remappedId = remapFid(r.formId);
		if (noClobber && raceCache.count(remappedId))
			continue;
		CachedRACE cr;
		cr.editorId = r.editorId;
		cr.skinFormId = r.skinFormId != 0 ? remapFid(r.skinFormId) : 0;
		for (int sex = 0; sex < 2; sex++) {
			cr.skeletonModel[sex] = r.skeletonModel[sex];
			cr.behaviorGraph[sex] = r.behaviorGraph[sex];
		}
		raceCache[remappedId] = std::move(cr);
		if (!r.editorId.empty())
			raceByEditorId[r.editorId] = remappedId;
	}

	CollectNpcRecords(reader, filepath, remapFid);

	// Cache HDPTs
	for (auto& hp : reader.GetHeadParts()) {
		FormId remappedId = remapFid(hp.formId);
		CachedHeadPart chp;
		chp.editorId = hp.editorId;
		chp.model = hp.model;
		chp.type = hp.type;
		if (mainEspLoaded && mainEspHdptIds.count(remappedId))
			continue;
		if (noClobber && headPartCache.count(remappedId))
			continue;
		headPartCache[remappedId] = std::move(chp);
	}

	// Cache OTFT records. Overwrite (later master wins). Required so vanilla
	// NPC default outfits (DOFT) can be resolved even when the loaded main ESP
	// doesn't override the OTFT itself.
	// A remap is "safe" when every referenced top byte is the file's own
	// selfIndex or a master we successfully mapped to a main-ESP master.
	// References whose top byte falls through unchanged (override plugin has a
	// private master the main ESP doesn't list) would collide with whatever
	// main-ESP master happens to share that index and surface as a wrong
	// stub. When that happens we keep the previously cached OTFT/LVLI entry
	// (e.g. the main modular ESP's clean version) rather than letting a
	// broken override clobber it.
	auto remapIsSafe = [&](uint32_t fid) -> bool {
		uint8_t tb = (fid >> 24) & 0xFF;
		if (tb == selfIndex)
			return true;
		return masterRemap.find(tb) != masterRemap.end();
	};
	for (auto& ot : reader.GetOutfits()) {
		FormId remappedId = remapFid(ot.formId);
		CachedOTFT co;
		co.editorId = ot.editorId;
		co.sourcePlugin = wxFileName(wxString::FromUTF8(filepath)).GetFullName().ToStdString();
		co.items.reserve(ot.items.size());
		bool allSafe = true;
		for (uint32_t inam : ot.items) {
			if (!remapIsSafe(inam))
				allSafe = false;
			co.items.push_back(remapFid(inam));
		}
		if (noClobber && otftCache.count(remappedId))
			continue;
		if (!allSafe && otftCache.count(remappedId)) {
			wxLogMessage("  Skipping OTFT %08X override from '%s': contains unmappable master references", remappedId, filepath);
			continue;
		}
		otftCache[remappedId] = std::move(co);
	}

	// Cache LVLI records. Overwrite (later master wins). Needed so OTFTs that
	// reference leveled-item lists (variant outfits) can be expanded.
	const std::string pluginName = wxFileName(wxString::FromUTF8(filepath)).GetFullName().ToStdString();
	const bool masterFile = IsMasterFileName(pluginName);
	const size_t rank = masterFile ? PluginRank(pluginName) : 0;
	for (auto& li : reader.GetLeveledItems()) {
		FormId remappedId = remapFid(li.formId);
		CachedLVLI cl;
		cl.editorId = li.editorId;
		cl.flags = li.flags;
		cl.entries.reserve(li.entries.size());
		bool allSafe = true;
		for (auto& e : li.entries) {
			if (!remapIsSafe(e.reference))
				allSafe = false;
			cl.entries.emplace_back(remapFid(e.reference), e.level);
		}
		// The lists as the master files leave them (VanillaListArmors())
		if (masterFile) {
			auto rankIt = lvliVanillaRank.find(remappedId);
			if (rankIt == lvliVanillaRank.end() || rankIt->second <= rank) {
				lvliVanillaRank[remappedId] = rank;
				lvliVanilla[remappedId] = cl;
			}
		}
		if (noClobber && lvliCache.count(remappedId))
			continue;
		if (!allSafe && lvliCache.count(remappedId)) {
			wxLogMessage("  Skipping LVLI %08X override from '%s': contains unmappable master references", remappedId, filepath);
			continue;
		}
		lvliCache[remappedId] = std::move(cl);
	}

	if (const auto& invalid = reader.GetInvalidFormIds(); !invalid.empty())
		wxLogWarning("LeveledListData: %s has %zu FormIDs with a file index above its %zu masters (e.g. %08X); as in game, they are read as its own records",
					 wxString(filepath),
					 invalid.size(),
					 fileMasters.size(),
					 *invalid.begin());
}

// ---------------------------------------------------------------------------
// MakeStubPiece — placeholder for unresolved ARMO references
// ---------------------------------------------------------------------------

OutfitPiece LeveledListData::MakeStubPiece(FormId formId) {
	OutfitPiece piece;
	piece.formId = formId;
	piece.name = "[" + FormIdToString(formId) + "]";
	piece.armorType = "Unknown";
	return piece;
}

// ---------------------------------------------------------------------------
// BuildOutfitFromOtft — assemble OutfitEntry from a cached OTFT
// ---------------------------------------------------------------------------

// Forward declaration; defined later in this TU.
static void AddPiecesFromArmo(lldata::FormId formId,
							  const CachedArmo& armo,
							  const std::unordered_map<lldata::FormId, CachedArmo>& armoCache,
							  const std::unordered_map<lldata::FormId, CachedARMA>& armaCache,
							  const std::unordered_map<lldata::FormId, CachedTXST>& txstCache,
							  std::vector<OutfitPiece>& outPieces);

const CachedArmo* LeveledListData::FindArmoOfRecord(const std::string& plugin, uint32_t localId, FormId& formId) const {
	uint16_t globalIdx = 0;
	if (!FindLoadedPlugin(plugin, globalIdx))
		return nullptr;
	formId = EncodeFormId(globalIdx, localId);
	auto armoIt = armoCache.find(formId);
	return armoIt != armoCache.end() ? &armoIt->second : nullptr;
}

LeveledListData::ArmoRecord LeveledListData::ArmoRecordOf(FormId formId, const CachedArmo& armo) const {
	return ArmoRecord{armo.editorId, LookupGlobalPluginName(FormIdPlugin(formId)), static_cast<uint32_t>(formId & 0x00FFFFFFu), DecodeBodySlots(armo.bodySlotFlags)};
}

std::optional<LeveledListData::ArmoRecord> LeveledListData::ArmoOfRecord(const std::string& plugin, uint32_t localId) const {
	FormId formId = 0;
	const CachedArmo* armo = FindArmoOfRecord(plugin, localId, formId);
	if (!armo)
		return std::nullopt;
	return ArmoRecordOf(formId, *armo);
}

std::optional<std::vector<std::pair<uint16_t, LeveledListData::ArmoRecord>>> LeveledListData::VanillaListArmors(const std::string& editorId) const {
	// Lowest FormID first, should several master files define a list with this EditorID.
	const std::string wanted = ToLower(editorId);
	std::optional<FormId> listId;
	for (const auto& [formId, list] : lvliVanilla)
		if ((!listId || formId < *listId) && ToLower(list.editorId) == wanted)
			listId = formId;
	if (!listId)
		return std::nullopt;

	std::vector<std::pair<uint16_t, ArmoRecord>> armors;
	std::set<FormId> open; // the lists being expanded, against cycles
	std::function<void(FormId, uint16_t)> collect = [&](FormId formId, uint16_t parentLevel) {
		auto listIt = lvliVanilla.find(formId);
		if (listIt == lvliVanilla.end() || !open.insert(formId).second)
			return;
		for (const auto& [ref, level] : listIt->second.entries) {
			const uint16_t entryLevel = std::max(parentLevel, level);
			if (auto armoIt = armoCache.find(ref); armoIt != armoCache.end())
				armors.push_back({entryLevel, ArmoRecordOf(ref, armoIt->second)});
			else
				collect(ref, entryLevel);
		}
		open.erase(formId);
	};
	collect(*listId, 0);
	return armors;
}

std::optional<std::vector<OutfitPiece>> LeveledListData::PiecesOfRecord(const std::string& plugin, uint32_t localId) const {
	FormId formId = 0;
	const CachedArmo* armo = FindArmoOfRecord(plugin, localId, formId);
	if (!armo)
		return std::nullopt;
	std::vector<OutfitPiece> pieces;
	AddPiecesFromArmo(formId, *armo, armoCache, armaCache, txstCache, pieces);
	return pieces;
}

OutfitEntry LeveledListData::BuildOutfitFromOtft(FormId otftId, int& groupCounter, int* outPieces, int* outUnresolved) const {
	OutfitEntry entry;
	entry.formId = otftId;
	auto otftIt = otftCache.find(otftId);
	if (otftIt == otftCache.end()) {
		char buf[40];
		std::snprintf(buf, sizeof(buf), "%016llX", static_cast<unsigned long long>(otftId));
		entry.loadDiagnostics = std::string("OTFT FormID ") + buf + " is not in the cache. The plugin that defines this OTFT is either inactive in Plugins.txt, failed to load, or doesn't declare it natively (and no override re-defined it).";
		return entry;
	}

	return BuildOutfit(otftIt->second, otftId, groupCounter, outPieces, outUnresolved);
}

OutfitEntry LeveledListData::BuildOutfit(const CachedOTFT& otft, FormId otftId, int& groupCounter, int* outPieces, int* outUnresolved) const {
	OutfitEntry entry;
	entry.formId = otftId;
	entry.editorId = otft.editorId;
	entry.name = otft.editorId;
	entry.sourcePlugin = otft.sourcePlugin;
	entry.minLevel = 1;

	int totalPieces = 0;
	int unresolvedCount = 0;
	auto logUnresolved = [&](lldata::FormId fid) {
		std::string plugin = LookupGlobalPluginName(FormIdPlugin(fid));
		wxLogWarning("  Outfit '%s' (%s): reference %06X of %s is neither an ARMO nor an LVLI in the cache",
					 wxString(otft.editorId),
					 wxString(otft.sourcePlugin),
					 static_cast<unsigned>(FormIdLocal(fid)),
					 plugin.empty() ? std::string("an unmapped master") : "'" + plugin + "'");
	};

	for (lldata::FormId itemId : otft.items) {
		// Direct ARMO reference?
		auto armoIt = armoCache.find(itemId);
		if (armoIt != armoCache.end()) {
			std::vector<OutfitPiece> resolved;
			AddPiecesFromArmo(itemId, armoIt->second, armoCache, armaCache, txstCache, resolved);
			for (auto& p : resolved) {
				entry.pieces.push_back(std::move(p));
				++totalPieces;
			}
			continue;
		}

		// LVLI reference? Resolve with Use Any group tracking.
		auto lvliIt = lvliCache.find(itemId);
		if (lvliIt != lvliCache.end()) {
			std::vector<OutfitPiece> resolvedPieces;
			std::vector<std::pair<lldata::FormId, uint16_t>> unresolvedRefs;
			ResolveLVLIGrouped(itemId, 1, {}, groupCounter, resolvedPieces, unresolvedRefs, entry.useAnyGroupNames, entry.useAnyGroups);

			// Deduplicate ARMOs: within each gating path, keep first occurrence
			// of each (FormID, nifPath). Across different paths the same ARMO
			// is expected (variants share common pieces).
			{
				std::set<std::tuple<std::vector<std::pair<int, int>>, lldata::FormId, std::string>> seen;
				std::vector<OutfitPiece> deduped;
				for (auto& p : resolvedPieces) {
					auto key = std::make_tuple(p.useAnyPath, p.formId, p.nifPath);
					if (seen.insert(key).second)
						deduped.push_back(std::move(p));
				}
				resolvedPieces = std::move(deduped);
			}

			for (auto& piece : resolvedPieces) {
				if (!piece.useAnyPath.empty()) {
					std::string pathStr;
					for (auto& [g, v] : piece.useAnyPath) {
						if (!pathStr.empty())
							pathStr += " > ";
						pathStr += std::to_string(g) + "/" + std::to_string(v);
					}
					wxLogMessage("  LVLI piece '%s' [%08X]: path=%s", wxString(piece.name), piece.formId, pathStr);
				}
				entry.pieces.push_back(std::move(piece));
				++totalPieces;
			}

			// Create stub pieces for unresolved references
			for (auto& [fid, level] : unresolvedRefs) {
				logUnresolved(fid);
				entry.pieces.push_back(MakeStubPiece(fid));
				++unresolvedCount;

				if (level > entry.minLevel)
					entry.minLevel = level;
			}
			continue;
		}

		// Neither ARMO nor LVLI — create stub
		logUnresolved(itemId);
		entry.pieces.push_back(MakeStubPiece(itemId));
		++unresolvedCount;
	}

	// Final dedup pass across the entire outfit. Some OTFTs list multiple
	// distinct ARMOs that share the same mesh path (e.g. SaltLemon Wine
	// Duchess has separate ARMO records 71000810 and 71000835 both pointing
	// at Nails_1.nif). These render identically and look like UI duplicates
	// to the user. Collapse them by (nifPath, useAnyPath); keep the first
	// occurrence so the original ordering and the per-gate dedup above are
	// preserved.
	{
		std::set<std::pair<std::string, std::vector<std::pair<int, int>>>> seenPieces;
		std::vector<OutfitPiece> deduped;
		deduped.reserve(entry.pieces.size());
		for (auto& p : entry.pieces) {
			// Don't collapse stubs (empty nifPath) — they carry distinct
			// FormIDs the user may want to see listed.
			if (p.nifPath.empty()) {
				deduped.push_back(std::move(p));
				continue;
			}
			auto key = std::make_pair(p.nifPath, p.useAnyPath);
			if (seenPieces.insert(key).second)
				deduped.push_back(std::move(p));
		}
		entry.pieces = std::move(deduped);
	}

	// Tally resolvable (has nifPath) vs stub pieces — and stash on the entry
	// so the previewer's tooltip can explain why an outfit ended up empty.
	int resolved = 0;
	int stubs = 0;
	for (auto& p : entry.pieces) {
		if (p.nifPath.empty())
			++stubs;
		else
			++resolved;
	}
	entry.resolvedPieceCount = resolved;
	entry.unresolvedPieceCount = stubs;

	if (resolved == 0) {
		char fbuf[40];
		std::snprintf(fbuf, sizeof(fbuf), "%016llX", static_cast<unsigned long long>(otftId));
		if (otft.items.empty()) {
			entry.loadDiagnostics = std::string("OTFT '") + otft.editorId + "' (" + fbuf + ", plugin '" + otft.sourcePlugin + "') has 0 INAM entries — empty outfit definition.";
		}
		else if (stubs > 0) {
			entry.loadDiagnostics = std::string("OTFT '") + otft.editorId + "' (" + fbuf + ", plugin '" + otft.sourcePlugin + "') lists " + std::to_string(otft.items.size()) + " item(s) but " + std::to_string(stubs) + " of them (all the renderable ones) couldn't be resolved to an ARMO or LVLI in the loaded plugin cache. Likely a dependency plugin is inactive or its master chain is incomplete.";
		}
		else {
			entry.loadDiagnostics = std::string("OTFT '") + otft.editorId + "' (" + fbuf + ", plugin '" + otft.sourcePlugin + "') produced 0 renderable pieces (no ARMOs with a mesh path). The items resolved but every ARMO had an empty model field.";
		}
	}

	if (outPieces)
		*outPieces = static_cast<int>(entry.pieces.size()) - unresolvedCount;
	if (outUnresolved)
		*outUnresolved = unresolvedCount;
	return entry;
}

// ---------------------------------------------------------------------------
// ResolveNpcDefaultOutfit — DOFT → OTFT → OutfitEntry for NPC mode
// ---------------------------------------------------------------------------

const OutfitEntry* LeveledListData::ResolveNpcDefaultOutfit(const NPCEntry& npc) {
	auto cached = npcOutfitCache.find(npc.Key());
	if (cached != npcOutfitCache.end())
		return &cached->second;

	// All active mod plugins (and the OTFT/LVLI overrides they carry) were
	// loaded once at the end of LoadESP via LoadAllActivePlugins, so otftCache
	// and lvliCache already reflect the load-order winner.

	if (npc.defaultOutfitFormId == 0) {
		if (npc.defaultOutfitFormIdRaw == 0) {
			// NPC has no DOFT at all — typical for creatures (e.g. Ice Wraith,
			// Wolf, Draugr animals). Nothing to render and nothing to warn about.
			wxLogMessage("ResolveNpcDefaultOutfit: NPC '%s' has no DOFT subrecord (creature or unequipped NPC)", npc.editorId.c_str());
			return nullptr;
		}

		// DOFT set but its source plugin isn't a master of the loaded ESP.
		// Lazy-load the defining plugin via EnsureDynamicMaster so the OTFT
		// (and any LVLI/ARMO it references) end up in the caches, then remap
		// the raw FormID into the synthetic master space.
		if (baseDataPath.empty() || npc.defaultOutfitSourcePlugin.empty()) {
			wxLogWarning("ResolveNpcDefaultOutfit: NPC '%s' DOFT unresolvable (raw=%08X, source='%s' — no baseDataPath or source plugin)",
						 npc.editorId.c_str(),
						 npc.defaultOutfitFormIdRaw,
						 npc.defaultOutfitSourcePlugin.c_str());
			return nullptr;
		}

		// Find the source plugin on disk (case-insensitive).
		std::string srcPath = baseDataPath + npc.defaultOutfitSourcePlugin;
		if (!wxFileName::FileExists(wxString::FromUTF8(srcPath))) {
			srcPath = ResolveCaseInsensitive(baseDataPath, npc.defaultOutfitSourcePlugin);
			if (srcPath.empty()) {
				wxLogWarning("ResolveNpcDefaultOutfit: NPC '%s' source plugin '%s' not found on disk", npc.editorId.c_str(), npc.defaultOutfitSourcePlugin.c_str());
				return nullptr;
			}
		}

		// Read the source plugin's master list so we can map the raw DOFT FormID
		// to whichever plugin actually defines the OTFT record.
		esp::ESPReader probe;
		if (!probe.Load(srcPath, {})) {
			wxLogWarning("ResolveNpcDefaultOutfit: failed to open source plugin '%s'", srcPath.c_str());
			return nullptr;
		}
		auto& srcMasters = probe.GetMasters();
		uint8_t srcSelfIdx = static_cast<uint8_t>(srcMasters.size());
		uint8_t doftTopByte = (npc.defaultOutfitFormIdRaw >> 24) & 0xFF;
		uint32_t doftBase = npc.defaultOutfitFormIdRaw & 0x00FFFFFF;

		std::string otftDefiningPlugin;
		if (doftTopByte == srcSelfIdx)
			otftDefiningPlugin = srcPath;
		else if (doftTopByte < srcMasters.size()) {
			std::string masterPath = baseDataPath + srcMasters[doftTopByte];
			if (!wxFileName::FileExists(wxString::FromUTF8(masterPath)))
				masterPath = ResolveCaseInsensitive(baseDataPath, srcMasters[doftTopByte]);
			otftDefiningPlugin = masterPath;
		}

		if (otftDefiningPlugin.empty()) {
			wxLogWarning("ResolveNpcDefaultOutfit: NPC '%s' OTFT %08X — defining plugin not located on disk", npc.editorId.c_str(), npc.defaultOutfitFormIdRaw);
			return nullptr;
		}

		uint16_t synthIdx = EnsureDynamicMaster(otftDefiningPlugin, /*masterLoadDepth*/ 0, /*noClobber*/ true);
		if (synthIdx == 0) {
			wxLogWarning("ResolveNpcDefaultOutfit: NPC '%s' lazy-load of '%s' failed", npc.editorId.c_str(), otftDefiningPlugin.c_str());
			return nullptr;
		}

		FormId lazyOtftId = EncodeFormId(synthIdx, doftBase);
		if (otftCache.find(lazyOtftId) == otftCache.end()) {
			wxLogWarning("ResolveNpcDefaultOutfit: NPC '%s' OTFT %08X not present in '%s' after lazy-load", npc.editorId.c_str(), lazyOtftId, otftDefiningPlugin.c_str());
			return nullptr;
		}

		// Mutate the NPC entry so subsequent calls / the cache hit the resolved
		// ID directly. The NPC list owns these entries by reference so this
		// edit is harmless and avoids re-running the probe on next click.
		const_cast<NPCEntry&>(npc).defaultOutfitFormId = lazyOtftId;
		wxLogMessage("ResolveNpcDefaultOutfit: NPC '%s' lazy-resolved DOFT raw=%08X -> %08X (defined in '%s')",
					 npc.editorId.c_str(),
					 npc.defaultOutfitFormIdRaw,
					 lazyOtftId,
					 otftDefiningPlugin.c_str());
	}

	if (otftCache.find(npc.defaultOutfitFormId) == otftCache.end()) {
		wxLogMessage("ResolveNpcDefaultOutfit: OTFT %08X for NPC '%s' not in otftCache", npc.defaultOutfitFormId, npc.editorId.c_str());
		return nullptr;
	}

	// Use a per-call group counter so group IDs don't collide with the main
	// outfit list. NPC-mode outfits live in their own cache and never coexist
	// with the main outfits in the previewer's useAnyGroups_ vector.
	int groupCounter = 100000 + static_cast<int>(npcOutfitCache.size());
	OutfitEntry entry = BuildOutfitFromOtft(npc.defaultOutfitFormId, groupCounter);
	if (entry.pieces.empty()) {
		wxLogMessage("ResolveNpcDefaultOutfit: OTFT %08X built empty for NPC '%s'", npc.defaultOutfitFormId, npc.editorId.c_str());
		return nullptr;
	}

	// Use the NPC's full name (or editor id) for the display name so the UI
	// can show "Lydia — default outfit" rather than the OTFT editor id.
	const std::string& shown = !npc.fullName.empty() ? npc.fullName : npc.editorId;
	entry.name = shown + " — " + entry.editorId;

	auto [it, inserted] = npcOutfitCache.emplace(npc.Key(), std::move(entry));
	(void)inserted;
	return &it->second;
}

// ---------------------------------------------------------------------------
// ResolveModelPath — follow TNAM template chain to find models
// ---------------------------------------------------------------------------

/// Resolve the worn mesh paths and ARMA records for an ARMO.
/// Returns a list of (mesh path, ARMA pointer) pairs.
static std::vector<std::pair<std::string, const CachedARMA*>> ResolveWornMeshes(const CachedArmo& armo,
																				const std::unordered_map<lldata::FormId, CachedArmo>& armoCache,
																				const std::unordered_map<lldata::FormId, CachedARMA>& armaCache) {
	std::vector<std::pair<std::string, const CachedARMA*>> results;
	std::set<std::string> seenNifs;

	// Add an ARMA's model to results. If femaleOnly is true, only use modelFemale.
	auto addArma = [&](lldata::FormId armaId, bool femaleOnly) {
		auto it = armaCache.find(armaId);
		if (it == armaCache.end()) {
			if (!femaleOnly)
				wxLogWarning("  ARMA %08X not found in cache", armaId);
			return;
		}
		const std::string& model = !it->second.modelFemale.empty() ? it->second.modelFemale : (femaleOnly ? std::string{} : it->second.modelMale);
		if (!model.empty()) {
			std::string normalized = NormalizeMeshPath(model);
			if (seenNifs.insert(normalized).second)
				results.push_back({model, &it->second});
		}
	};

	// Two-pass collection for each set of ARMAs:
	// Pass 1 — female models only (avoids loading male-only race variants for female previews)
	// Pass 2 — male fallback only if pass 1 found nothing
	auto collectArmatures = [&](const std::vector<lldata::FormId>& ids) {
		for (lldata::FormId armaId : ids)
			addArma(armaId, true);
		if (results.empty()) {
			for (lldata::FormId armaId : ids)
				addArma(armaId, false);
		}
	};

	// Try this ARMO's ARMA references first
	collectArmatures(armo.armatureIds);

	// If no meshes found, follow template chain (enchanted copies inherit from base armor)
	if (results.empty()) {
		lldata::FormId tid = armo.templateId;
		for (int depth = 0; depth < 10 && tid != 0; ++depth) {
			auto tit = armoCache.find(tid);
			if (tit == armoCache.end())
				break;

			collectArmatures(tit->second.armatureIds);

			if (!results.empty())
				break;

			tid = tit->second.templateId;
		}
	}

	return results;
}

/// Build OutfitPiece(s) from a cached ARMO, resolving worn meshes through ARMA.
static void AddPiecesFromArmo(lldata::FormId formId,
							  const CachedArmo& armo,
							  const std::unordered_map<lldata::FormId, CachedArmo>& armoCache,
							  const std::unordered_map<lldata::FormId, CachedARMA>& armaCache,
							  const std::unordered_map<lldata::FormId, CachedTXST>& txstCache,
							  std::vector<OutfitPiece>& outPieces) {
	auto meshes = ResolveWornMeshes(armo, armoCache, armaCache);

	if (meshes.empty()) {
		// Add a single piece with no mesh so it's visible as "missing" in logs
		OutfitPiece piece;
		piece.formId = formId;
		piece.name = armo.fullName;
		piece.editorId = armo.editorId;
		piece.armorType = armo.armorType;
		piece.bodySlots = DecodeBodySlots(armo.bodySlotFlags);
		outPieces.push_back(std::move(piece));
		return;
	}

	for (auto& [modelPath, arma] : meshes) {
		OutfitPiece piece;
		piece.formId = formId;
		piece.name = armo.fullName;
		piece.editorId = armo.editorId;
		piece.armorType = armo.armorType;
		// Use ARMO-level body slot flags — the ARMO record is the authoritative declaration
		// of which body slots this armor piece occupies, matching how the game processes it.
		piece.bodySlots = DecodeBodySlots(armo.bodySlotFlags);
		piece.nifPath = NormalizeMeshPath(modelPath);

		// Resolve alternate textures from the matched ARMA
		if (arma) {
			// Capture race(s) targeted by this ARMA so the previewer can filter
			// out pieces whose ARMA doesn't apply to the selected NPC's race
			// (e.g. ARMOs that bundle one ARMA per race).
			piece.armaRaceFormId = arma->raceFormId;
			piece.armaAdditionalRaceFormIds = arma->additionalRaceFormIds;
			// Capture the ARMA's body slot flags. They are usually a superset
			// of the ARMO flags and list every dismember partition the NIF's
			// shapes are allowed to use — used by the previewer to hide shapes
			// (e.g. SMP/collision rigging meshes) whose partition isn't
			// covered by this ARMA.
			piece.armaBodySlots = DecodeBodySlots(arma->bodySlotFlags);
			piece.armaSlotFlags = arma->bodySlotFlags;
			piece.armaPriorityMale = arma->priorityMale;
			piece.armaPriorityFemale = arma->priorityFemale;

			auto addOverrides = [&](const std::vector<CachedAlternateTexture>& altTexList, std::vector<TextureOverride>& out) {
				for (auto& at : altTexList) {
					auto txstIt = txstCache.find(at.txstFormId);
					if (txstIt == txstCache.end())
						continue;
					TextureOverride ovr;
					ovr.shapeName = at.shapeName;
					for (int i = 0; i < 8; ++i)
						ovr.textures[i] = txstIt->second.textures[i];
					out.push_back(std::move(ovr));
				}
			};
			addOverrides(arma->altTexFemale.empty() ? arma->altTexMale : arma->altTexFemale, piece.textureOverrides);

			// The same ARMA's model for male actors, with its alternate textures.
			piece.nifPathMale = arma->modelMale.empty() ? piece.nifPath : NormalizeMeshPath(arma->modelMale);
			addOverrides(arma->modelMale.empty() || arma->altTexMale.empty() ? arma->altTexFemale : arma->altTexMale, piece.textureOverridesMale);
		}
		else
			piece.nifPathMale = piece.nifPath;
		outPieces.push_back(std::move(piece));
	}
}

// ---------------------------------------------------------------------------
// LoadESP
// ---------------------------------------------------------------------------

namespace {
// The record types the plugin loads read.
const std::set<std::string> kLoadedRecordTypes = {"ARMO", "ARMA", "TXST", "LVLI", "OTFT", "HDPT", "KYWD", "FACT", "CLAS", "CSTY", "VTYP", "RACE", "NPC_", "WTHR", "CLMT", "WRLD", "IMGS"};
} // namespace

void LeveledListData::ResetCaches() {
	outfits.clear();
	npcs.clear();
	npcIndexByKey.clear();
	npcRecords.clear();
	armoCache.clear();
	armaCache.clear();
	txstCache.clear();
	lvliCache.clear();
	lvliVanilla.clear();
	lvliVanillaRank.clear();
	otftCache.clear();
	raceCache.clear();
	raceByEditorId.clear();
	npcSkinCache.clear();
	headPartCache.clear();
	npcSkinOverrides.clear();
	npcOutfitCache.clear();
	// dynamicMasters MUST be cleared too: it tracks which plugins were
	// loaded into raceCache/armoCache via EnsureDynamicMaster. If left
	// populated across reloads, EnsureDynamicMaster() short-circuits and
	// returns the cached synthetic index without re-loading the records
	// into the just-cleared caches, leaving NPC race/skin overrides
	// unresolvable (e.g. body/hands/feet NIFs disappear after ESP reload).
	dynamicMasters.clear();
	espMasters.clear();
	pluginIndexByName.clear();
	espFilename.clear();
	mainEspArmoIds.clear();
	mainEspArmaIds.clear();
	mainEspTxstIds.clear();
	mainEspOtftIds.clear();
	mainEspLvliIds.clear();
	mainEspRaceIds.clear();
	mainEspHdptIds.clear();
	mainEspLoaded = false;
	loadInfo.clear();
}

void LeveledListData::BuildOutfitList(size_t pluginCount, size_t pluginsLoaded) {
	// Build outfit entries from OTFT records
	int totalPieces = 0;
	int unresolvedCount = 0;
	int groupCounter = 0;

	for (auto& [otftId, otft] : otftCache) {
		int builtPieces = 0;
		int builtUnresolved = 0;
		OutfitEntry entry = BuildOutfitFromOtft(otftId, groupCounter, &builtPieces, &builtUnresolved);
		totalPieces += builtPieces;
		unresolvedCount += builtUnresolved;
		outfits.push_back(std::move(entry));
	}

	// Sort by name
	std::sort(outfits.begin(), outfits.end(), [](const OutfitEntry& a, const OutfitEntry& b) { return a.name < b.name; });

	// Build load info string
	char buf[256];
	snprintf(buf,
			 sizeof(buf),
			 "%zu outfits, %d pieces (%d unresolved), %zu ARMOs, %zu ARMAs, "
			 "%zu LVLIs, %zu %s (%zu loaded)",
			 outfits.size(),
			 totalPieces,
			 unresolvedCount,
			 armoCache.size(),
			 armaCache.size(),
			 lvliCache.size(),
			 pluginCount,
			 mainEspLoaded ? "masters" : "plugins",
			 pluginsLoaded);
	loadInfo = buf;
	wxLogMessage("LeveledListData: %s", loadInfo);
}

bool LeveledListData::LoadLoadOrder() {
	ResetCaches();
	if (baseDataPath.empty()) {
		wxLogError("LeveledListData: Load order: no game data folder");
		return false;
	}
	espDirectory = baseDataPath;

	// The load order takes the slots of the main ESP's masters, in load
	// order; the main ESP's slot stays empty.
	for (auto& plugin : GetEngineLoadOrder()) {
		pluginIndexByName[ToLower(plugin.name)] = static_cast<uint16_t>(espMasters.size());
		espMasters.push_back(plugin.name);
	}
	if (espMasters.empty()) {
		wxLogError("LeveledListData: Load order: no active plugins");
		return false;
	}

	size_t loaded = 0;
	for (size_t i = 0; i < espMasters.size(); ++i) {
		const std::string path = PluginPath(espMasters[i]);
		if (path.empty()) {
			wxLogError("LeveledListData: Load order: %s is not in the Data folder", espMasters[i]);
			continue;
		}
		LoadRecordsFromESP(path, kLoadedRecordTypes, static_cast<uint16_t>(i));
		++loaded;
	}
	wxLogMessage("LeveledListData: Load order: loaded %zu/%zu plugins: %zu ARMOs, %zu ARMAs in cache", loaded, espMasters.size(), armoCache.size(), armaCache.size());
	LoadOutputPlugin();

	BuildOutfitList(espMasters.size(), loaded);
	BuildNpcList();
	return true;
}

bool LeveledListData::LoadESP(const std::string& filepath) {
	ResetCaches();

	espDirectory = DirectoryOf(filepath);

	// Load the main ESP first
	esp::ESPReader mainReader;
	if (!mainReader.Load(filepath, kLoadedRecordTypes)) {
		wxLogError("LeveledListData: Failed to load %s", filepath);
		return false;
	}

	espFilename = mainReader.GetFilename();
	CacheEngineRecords(mainReader);

	// Load master files. The main ESP's TES4 master list is a flat dependency
	// declaration; its declared *order* is not authoritative for override
	// resolution (the game uses plugins.txt). To pick the correct override
	// winner without reading plugins.txt, we topologically sort the master list
	// using each master's own TES4 master list — if A is a master of B, A must
	// load before B. Pairs with no dependency relation fall back to declared
	// order (which is fine: neither can override the other for FormID-keyed
	// records since they live in different cache namespaces).
	//
	// Crucial: `masterIdx` passed to LoadRecordsFromESP stays the *declared*
	// index, because the main ESP's records reference masters by that index
	// for FormID remapping. Only the iteration order changes.
	auto masters = mainReader.GetMasters();
	espMasters = masters; // Store for FormID remapping in skin texture resolution
	for (size_t mi = 0; mi < espMasters.size(); ++mi)
		pluginIndexByName.emplace(ToLower(espMasters[mi]), static_cast<uint16_t>(mi));
	pluginIndexByName.emplace(ToLower(espFilename), static_cast<uint16_t>(espMasters.size()));

	// Resolve each master's full path on disk (same probing as the load below).
	auto resolveMasterPath = [&](const std::string& masterName) -> std::string {
		std::string p = ResolveCaseInsensitive(espDirectory, masterName);
		if (p.empty() && !baseDataPath.empty())
			p = ResolveCaseInsensitive(baseDataPath, masterName);
		return p;
	};

	// The master chain: the main ESP's masters (chain indices 0 .. N-1, same
	// as their declared index) followed by the masters' own masters that the
	// main ESP doesn't list, recursively (indirect masters). The masters'
	// records reference their own masters by FormID, so an indirect master
	// must be loaded — into a dynamic-master slot — before the master that
	// references it; otherwise LoadRecordsFromESP can't remap those
	// references and the pieces they point to stay unresolved.
	std::vector<std::string> chainNames = masters;
	std::vector<std::string> chainPaths(masters.size());
	for (size_t mi = 0; mi < masters.size(); ++mi)
		chainPaths[mi] = resolveMasterPath(masters[mi]);

	// Index the chain by lowercase name for dependency lookup.
	std::unordered_map<std::string, size_t> indexByName;
	indexByName.reserve(masters.size());
	for (size_t mi = 0; mi < masters.size(); ++mi)
		indexByName.emplace(ToLower(masters[mi]), mi);

	// For each chain plugin, read its own TES4 master list; masters not yet in
	// the chain are appended to it (and read in turn).
	const std::string espFilenameLower = ToLower(espFilename);
	std::vector<std::vector<size_t>> chainDeps; // chainDeps[c] = chain indices of c's own masters
	for (size_t ci = 0; ci < chainNames.size(); ++ci) {
		chainDeps.emplace_back();
		if (chainPaths[ci].empty())
			continue;
		for (auto& depName : esp::ESPReader::ReadPluginMasters(chainPaths[ci])) {
			if (ToLower(depName) == espFilenameLower)
				continue; // a master depending on the main ESP is a cycle, ignore
			auto [it, added] = indexByName.emplace(ToLower(depName), chainNames.size());
			if (added) {
				chainNames.push_back(depName);
				chainPaths.push_back(resolveMasterPath(depName));
			}
			if (it->second != ci) // self-reference, ignore
				chainDeps[ci].push_back(it->second);
		}
	}

	// Record edges (depIdx → ci): a plugin's masters load before it.
	std::vector<std::vector<size_t>> outEdges(chainNames.size()); // outEdges[a] = b means a must load before b
	std::vector<int> inDegree(chainNames.size(), 0);
	for (size_t ci = 0; ci < chainNames.size(); ++ci) {
		for (size_t depIdx : chainDeps[ci]) {
			outEdges[depIdx].push_back(ci);
			++inDegree[ci];
		}
	}

	// Kahn's algorithm: pick zero-in-degree masters in declared order to make the
	// fallback deterministic and aligned with the original list.
	std::vector<size_t> loadOrder;
	loadOrder.reserve(chainNames.size());
	std::vector<bool> queued(chainNames.size(), false);
	auto enqueueReady = [&](size_t startFrom) {
		for (size_t i = startFrom; i < chainNames.size(); ++i) {
			if (!queued[i] && inDegree[i] == 0) {
				loadOrder.push_back(i);
				queued[i] = true;
			}
		}
	};
	enqueueReady(0);
	for (size_t cursor = 0; cursor < loadOrder.size(); ++cursor) {
		size_t cur = loadOrder[cursor];
		for (size_t next : outEdges[cur]) {
			if (--inDegree[next] == 0 && !queued[next]) {
				loadOrder.push_back(next);
				queued[next] = true;
			}
		}
	}
	// Cycle / unreachable safety net: append anything we missed in declared order.
	if (loadOrder.size() < chainNames.size()) {
		wxLogWarning("LeveledListData: master dependency graph has cycles or unreachable nodes; appending remainder in declared order");
		for (size_t i = 0; i < chainNames.size(); ++i)
			if (!queued[i])
				loadOrder.push_back(i);
	}

	int mastersLoaded = 0;
	size_t indirectMasters = chainNames.size() - masters.size();
	size_t indirectLoaded = 0;
	for (size_t mi : loadOrder) {
		auto& masterName = chainNames[mi];
		const std::string& masterPath = chainPaths[mi];

		if (mi >= masters.size()) {
			if (masterPath.empty()) {
				wxLogWarning("LeveledListData: Indirect master not found: %s (a master of the main ESP's masters)", wxString(masterName));
				continue;
			}
			if (EnsureDynamicMaster(masterPath) != 0)
				++indirectLoaded;
			continue;
		}

		if (masterPath.empty()) {
			wxLogWarning("LeveledListData: Master not found: %s (index %zu)", wxString(masterName), mi);
			continue;
		}

		LoadRecordsFromESP(masterPath, kLoadedRecordTypes, static_cast<uint16_t>(mi));
		++mastersLoaded;
	}

	wxLogMessage("LeveledListData: After loading %d/%zu masters and %zu/%zu indirect masters: %zu ARMOs, %zu ARMAs in cache",
				 mastersLoaded,
				 masters.size(),
				 indirectLoaded,
				 indirectMasters,
				 armoCache.size(),
				 armaCache.size());

	// Now load the main ESP records (these take priority over masters)
	// We load after masters so the main ESP's records overwrite master records
	// Actually, let's load main ESP records into caches now
	for (auto& ar : mainReader.GetArmors()) {
		CachedArmo ca;
		ca.fullName = ar.fullName;
		ca.editorId = ar.editorId;
		ca.armorType = ar.armorType;
		ca.bodySlotFlags = ar.bodySlotFlags;
		ca.modelFemale = ar.modelFemale;
		ca.modelMale = ar.modelMale;
		ca.templateId = ar.templateId.value_or(0);
		ca.armatureIds.assign(ar.armatureIds.begin(), ar.armatureIds.end()); // main-ESP-local FormIDs already have main-ESP top byte
		ca.sourcePlugin = static_cast<uint16_t>(espMasters.size());
		armoCache[ar.formId] = std::move(ca);								 // overwrite any master version
		mainEspArmoIds.insert(ar.formId);
	}

	for (auto& aa : mainReader.GetArmorAddons()) {
		CachedARMA cam;
		cam.editorId = aa.editorId;
		cam.modelMale = aa.modelMale;
		cam.modelFemale = aa.modelFemale;
		cam.bodySlotFlags = aa.bodySlotFlags;
		cam.priorityMale = aa.priorityMale;
		cam.priorityFemale = aa.priorityFemale;
		cam.raceFormId = aa.raceId;																// main-ESP FormIDs need no remap
		cam.additionalRaceFormIds.assign(aa.additionalRaces.begin(), aa.additionalRaces.end()); // main-ESP FormIDs need no remap
		cam.skinTextureMale = aa.skinTextureMale;
		cam.skinTextureFemale = aa.skinTextureFemale;
		for (auto& at : aa.altTexFemale) {
			CachedAlternateTexture cat;
			cat.shapeName = at.shapeName;
			cat.txstFormId = at.texSetFormId;
			cat.index3D = at.index3D;
			cam.altTexFemale.push_back(std::move(cat));
		}
		for (auto& at : aa.altTexMale) {
			CachedAlternateTexture cat;
			cat.shapeName = at.shapeName;
			cat.txstFormId = at.texSetFormId;
			cat.index3D = at.index3D;
			cam.altTexMale.push_back(std::move(cat));
		}
		cam.sourcePlugin = static_cast<uint16_t>(espMasters.size());
		armaCache[aa.formId] = std::move(cam);
		mainEspArmaIds.insert(aa.formId);
	}

	for (auto& ts : mainReader.GetTextureSets()) {
		CachedTXST ct;
		ct.editorId = ts.editorId;
		for (int i = 0; i < 8; ++i)
			ct.textures[i] = ts.textures[i];
		ct.sourcePlugin = static_cast<uint16_t>(espMasters.size());
		txstCache[ts.formId] = std::move(ct);
		mainEspTxstIds.insert(ts.formId);
	}

	for (auto& li : mainReader.GetLeveledItems()) {
		CachedLVLI cl;
		cl.editorId = li.editorId;
		cl.flags = li.flags;
		for (auto& e : li.entries)
			cl.entries.emplace_back(e.reference, e.level);
		lvliCache[li.formId] = std::move(cl);
		mainEspLvliIds.insert(li.formId);
	}

	for (auto& ot : mainReader.GetOutfits()) {
		CachedOTFT co;
		co.editorId = ot.editorId;
		co.sourcePlugin = wxFileName(wxString::FromUTF8(espFilename)).GetFullName().ToStdString();
		co.items.assign(ot.items.begin(), ot.items.end());
		otftCache[ot.formId] = std::move(co);
		mainEspOtftIds.insert(ot.formId);
	}

	for (auto& hp : mainReader.GetHeadParts()) {
		CachedHeadPart chp;
		chp.editorId = hp.editorId;
		chp.model = hp.model;
		chp.type = hp.type;
		headPartCache[hp.formId] = std::move(chp);
		mainEspHdptIds.insert(hp.formId);
	}

	// Main-ESP FormIDs need no remap.
	CollectNpcRecords(mainReader, filepath, [](uint32_t fid) { return static_cast<FormId>(fid); });

	mainEspLoaded = true;

	// Eagerly apply non-master plugin overrides BEFORE building the outfit
	// list. Previously this scan ran lazily on the first NPC-outfit resolve,
	// which meant the outfit panel showed pre-override contents until the
	// user clicked into the NPC tab — and outfits whose pieces are only
	// resolvable via mod-side overrides (e.g. Octi/J3 Vampire variants) were
	// invisible on first load. Running it here also lets MoLLi-style
	// overrides that REMOVE entries from a vanilla LVLI take effect on the
	// initial outfit list rather than producing a stale set.
	LoadAllActivePlugins();
	LoadOutputPlugin();

	BuildOutfitList(masters.size(), static_cast<size_t>(mastersLoaded));
	BuildNpcList();

	return true;
}

// ---------------------------------------------------------------------------
// ResolveLVLI — recursive LVLI → ARMO resolution
// ---------------------------------------------------------------------------

void LeveledListData::ResolveLVLI(FormId formId,
								  uint16_t parentLevel,
								  std::vector<std::pair<lldata::FormId, uint16_t>>& armoRefs,
								  std::vector<std::pair<lldata::FormId, uint16_t>>& unresolvedRefs) const {
	auto it = lvliCache.find(formId);
	if (it == lvliCache.end())
		return;

	for (auto& [ref, level] : it->second.entries) {
		uint16_t effectiveLevel = std::max(parentLevel, level);

		// Is this an ARMO?
		if (armoCache.find(ref) != armoCache.end()) {
			armoRefs.emplace_back(ref, effectiveLevel);
			continue;
		}

		// Is this a nested LVLI?
		if (lvliCache.find(ref) != lvliCache.end()) {
			ResolveLVLI(ref, effectiveLevel, armoRefs, unresolvedRefs);
			continue;
		}

		// Unresolved reference (ARMO in a master we couldn't load)
		unresolvedRefs.emplace_back(ref, effectiveLevel);
	}
}

// ---------------------------------------------------------------------------
// ResolveLVLIGrouped — recursive LVLI → ARMO resolution with Use Any tracking
// ---------------------------------------------------------------------------

void LeveledListData::ResolveLVLIGrouped(FormId formId,
										 uint16_t parentLevel,
										 const std::vector<std::pair<int, int>>& parentPath,
										 int& groupCounter,
										 std::vector<OutfitPiece>& pieces,
										 std::vector<std::pair<lldata::FormId, uint16_t>>& unresolvedRefs,
										 std::map<int, std::string>& groupNames,
										 std::vector<OutfitGroupInfo>& groups) const {
	auto it = lvliCache.find(formId);
	if (it == lvliCache.end())
		return;

	auto& lvli = it->second;
	// LVLF flag 0x04 = "Use All" — every entry is worn together. When unset
	// the game picks exactly one entry, which is the variant semantics the
	// previewer surfaces as a selectable group.
	bool isUseAll = (lvli.flags & 0x04) != 0;

	if (isUseAll) {
		// Use All: every entry contributes pieces. The path is inherited from
		// the surrounding scope verbatim; this LVLI does not add a new gate.
		for (auto& [ref, level] : lvli.entries) {
			uint16_t effectiveLevel = std::max(parentLevel, level);

			auto armoIt = armoCache.find(ref);
			if (armoIt != armoCache.end()) {
				std::vector<OutfitPiece> resolved;
				AddPiecesFromArmo(ref, armoIt->second, armoCache, armaCache, txstCache, resolved);
				for (auto& piece : resolved) {
					piece.useAnyPath = parentPath;
					pieces.push_back(std::move(piece));
				}
				continue;
			}

			auto lvliIt2 = lvliCache.find(ref);
			if (lvliIt2 != lvliCache.end()) {
				ResolveLVLIGrouped(ref, effectiveLevel, parentPath, groupCounter, pieces, unresolvedRefs, groupNames, groups);
				continue;
			}

			unresolvedRefs.emplace_back(ref, effectiveLevel);
		}
	}
	else {
		// Not Use All ⇒ Use Any: introduce a new gate. Every distinct entry
		// becomes a variant of this group. Pieces from nested LVLIs inherit
		// the extended path so a deeper Use Any nests under this group's
		// variant.
		//
		// LVLIs frequently repeat the same reference multiple times to bias
		// the random selection toward that entry (weighted RNG). The previewer
		// surfaces variants as a dropdown for the user — repeating the same
		// armor as five separate dropdown entries is just visual noise, so we
		// collapse consecutive duplicates by ref FormID here. The first
		// occurrence's level wins; later duplicates are skipped entirely.
		std::vector<std::pair<lldata::FormId, uint16_t>> uniqueEntries;
		{
			std::set<uint32_t> seenRefs;
			for (auto& [ref, level] : lvli.entries) {
				if (seenRefs.insert(ref).second)
					uniqueEntries.emplace_back(ref, level);
			}
		}

		int groupId = groupCounter++;
		groupNames[groupId] = lvli.editorId;

		// Pre-allocate the group info entry so every variant slot — including
		// stub/unresolved references — appears in the variant tree even when
		// it produces no pieces.
		OutfitGroupInfo gi;
		gi.groupId = groupId;
		gi.label = lvli.editorId;
		if (!parentPath.empty()) {
			gi.parentGroupId = parentPath.back().first;
			gi.parentVariantIdx = parentPath.back().second;
		}
		int variantIdx = 0;
		wxLogMessage("  LVLI '%s' [%08X] is Use Any → group %d with %zu variants (depth %zu, deduped from %zu raw entries)",
					 wxString(lvli.editorId),
					 formId,
					 groupId,
					 uniqueEntries.size(),
					 parentPath.size(),
					 lvli.entries.size());

		for (auto& [ref, level] : uniqueEntries) {
			uint16_t effectiveLevel = std::max(parentLevel, level);

			std::vector<std::pair<int, int>> childPath = parentPath;
			childPath.emplace_back(groupId, variantIdx);

			OutfitVariantInfo vi;
			vi.variantIdx = variantIdx;
			vi.refFormId = ref;

			auto armoIt = armoCache.find(ref);
			if (armoIt != armoCache.end()) {
				vi.label = !armoIt->second.fullName.empty() ? armoIt->second.fullName : armoIt->second.editorId;
				if (vi.label.empty()) {
					char buf[16];
					std::snprintf(buf, sizeof(buf), "[%08X]", ref);
					vi.label = buf;
				}

				std::vector<OutfitPiece> resolved;
				AddPiecesFromArmo(ref, armoIt->second, armoCache, armaCache, txstCache, resolved);
				// AddPiecesFromArmo emits a placeholder piece with an empty
				// nifPath when its ARMA chain resolved no meshes — so a
				// "no-render" variant has resolved.size() == 1 but
				// resolved[0].nifPath.empty(). Count actually-renderable pieces.
				int rendCount = 0;
				for (auto& p : resolved) {
					if (!p.nifPath.empty())
						++rendCount;
				}
				if (rendCount == 0) {
					char rbuf[40];
					std::snprintf(rbuf, sizeof(rbuf), "%016llX", static_cast<unsigned long long>(ref));
					uint16_t globalIdx = static_cast<uint16_t>((ref >> 24) & 0xFFFFu);
					std::string pluginName = LookupGlobalPluginName(globalIdx);
					std::string d = std::string("ARMO 0x") + rbuf + " ('" + vi.label + "') is in armoCache";
					if (!pluginName.empty())
						d += " (defined by '" + pluginName + "')";
					d += ", has " + std::to_string(armoIt->second.armatureIds.size()) + " ARMA reference(s), but ResolveWornMeshes produced no usable model path. Either the ARMA records aren't in armaCache (their defining plugin isn't loaded), or every ARMA's MOD2/MOD3 (worn-mesh) field is empty.";
					vi.diagnostic = std::move(d);
				}
				for (auto& piece : resolved) {
					piece.useAnyPath = childPath;
					pieces.push_back(std::move(piece));
				}
				gi.variants.push_back(std::move(vi));
				++variantIdx;
				continue;
			}

			auto lvliIt2 = lvliCache.find(ref);
			if (lvliIt2 != lvliCache.end()) {
				vi.label = !lvliIt2->second.editorId.empty() ? lvliIt2->second.editorId : ([ref]() {
					char buf[16];
					std::snprintf(buf, sizeof(buf), "[%08X]", ref);
					return std::string(buf);
				})();
				vi.gatesSubLvli = true;

				size_t piecesBefore = pieces.size();
				ResolveLVLIGrouped(ref, effectiveLevel, childPath, groupCounter, pieces, unresolvedRefs, groupNames, groups);
				// Count renderable pieces added by the recursion (non-empty
				// nifPath). Placeholder pieces with empty nifPath are not
				// renderable.
				int rendAdded = 0;
				for (size_t pi = piecesBefore; pi < pieces.size(); ++pi) {
					if (!pieces[pi].nifPath.empty())
						++rendAdded;
				}
				if (rendAdded == 0) {
					char rbuf[40];
					std::snprintf(rbuf, sizeof(rbuf), "%016llX", static_cast<unsigned long long>(ref));
					size_t total = pieces.size() - piecesBefore;
					vi.diagnostic = std::string("Sub-LVLI 0x") + rbuf + " ('" + vi.label + "') resolved (record is in lvliCache) but produced 0 renderable pieces (" + std::to_string(total) + " placeholder piece(s) only — every entry inside it failed to resolve to a usable ARMO). Open the variant's descendants for per-entry detail.";
				}
				gi.variants.push_back(std::move(vi));
				++variantIdx;
				continue;
			}

			// Unresolved reference: still emit a variant slot so the tree UI
			// renders it (greyed-out in practice — the previewer will show the
			// stub label and selecting it just yields no pieces).
			char buf[24];
			std::snprintf(buf, sizeof(buf), "[%016llX]", static_cast<unsigned long long>(ref));
			vi.label = buf;
			vi.resolved = false;
			{
				uint16_t globalIdx = static_cast<uint16_t>((ref >> 24) & 0xFFFFu);
				std::string pluginName = LookupGlobalPluginName(globalIdx);
				char dbuf[32];
				std::snprintf(dbuf, sizeof(dbuf), "0x%016llX", static_cast<unsigned long long>(ref));
				std::string d = std::string("Variant refFormID ") + dbuf + " is not in armoCache or lvliCache.";
				if (pluginName.empty()) {
					if (globalIdx >= kUnmappedSlotBase) {
						d += " globalPluginIdx looks like a synth-slot fallback — the source LVLI references a master ('";
						char tb[8];
						std::snprintf(tb, sizeof(tb), "0x%02X", static_cast<unsigned>(globalIdx & 0xFFu));
						d += tb;
						d += "' in its own master list) that LeveledListData couldn't match to any active plugin in Plugins.txt.";
					}
					else {
						d += " globalPluginIdx maps to no loaded plugin (out of range).";
					}
				}
				else {
					d += " globalPluginIdx maps to '" + pluginName + "', which IS loaded — but its cache doesn't contain a record with the local FormID. Possibly the cache key encoding differs from what this LVLI stored.";
				}
				vi.diagnostic = std::move(d);
			}
			gi.variants.push_back(std::move(vi));

			unresolvedRefs.emplace_back(ref, effectiveLevel);
			++variantIdx;
		}

		groups.push_back(std::move(gi));
	}
}

// ---------------------------------------------------------------------------
// Filtering and search
// ---------------------------------------------------------------------------

std::vector<const OutfitEntry*> LeveledListData::FilterByLevel(uint16_t minLevel, uint16_t maxLevel) const {
	std::vector<const OutfitEntry*> result;
	for (auto& entry : outfits) {
		if (entry.minLevel >= minLevel && entry.minLevel <= maxLevel)
			result.push_back(&entry);
	}
	return result;
}

std::vector<const OutfitEntry*> LeveledListData::SearchByName(const std::string& query) const {
	std::vector<const OutfitEntry*> result;
	if (query.empty()) {
		for (auto& entry : outfits)
			result.push_back(&entry);
		return result;
	}

	std::string lowerQuery = ToLower(query);
	for (auto& entry : outfits) {
		if (ToLower(entry.name).find(lowerQuery) != std::string::npos || ToLower(entry.editorId).find(lowerQuery) != std::string::npos) {
			result.push_back(&entry);
		}
	}
	return result;
}

// ---------------------------------------------------------------------------
// NIF path resolution
// ---------------------------------------------------------------------------

std::string LeveledListData::ResolveNifPath(const std::string& relativePath) const {
	if (relativePath.empty())
		return {};

	// Try loose files first: the output mod's, then the Data folder's (case-insensitive, needed on Linux)
	std::string resolved = ResolveLooseFile(relativePath);
	if (!resolved.empty())
		return resolved;

	// Try BSA/BA2 archives (already case-insensitive internally)
	for (FSArchiveFile* archive : FSManager::archiveList()) {
		if (archive && archive->hasFile(relativePath))
			return relativePath; // FSManager can load it from archive
	}

	return {};
}

bool LeveledListData::GameFileExists(const std::string& relativePath) const {
	return !ResolveNifPath(relativePath).empty();
}

bool LeveledListData::ReadGameFile(const std::string& relativePath, std::vector<char>& outData) const {
	outData.clear();
	if (relativePath.empty())
		return false;

	std::string loosePath = ResolveLooseFile(relativePath);
	if (!loosePath.empty()) {
		std::ifstream file(loosePath, std::ios::binary);
		if (file) {
			outData.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
			return true;
		}
		wxLogError("ReadGameFile: Failed to open '%s'", loosePath);
		return false;
	}

	for (FSArchiveFile* archive : FSManager::archiveList()) {
		if (!archive || !archive->hasFile(relativePath))
			continue;
		wxMemoryBuffer buf;
		if (!archive->fileContents(relativePath, buf)) {
			wxLogError("ReadGameFile: Failed to extract '%s' from archive", relativePath);
			return false;
		}
		const char* bytes = static_cast<const char*>(buf.GetData());
		outData.assign(bytes, bytes + buf.GetDataLen());
		return true;
	}
	return false;
}

LeveledListData::RaceAnimationFiles LeveledListData::GetRaceAnimationFiles(FormId raceFormId, bool female) const {
	RaceAnimationFiles files;
	auto it = raceCache.find(raceFormId);
	if (it == raceCache.end())
		return files;

	auto toDataPath = [](const std::string& meshesRelative) -> std::string {
		if (meshesRelative.empty())
			return {};
		std::string p = "meshes/" + meshesRelative;
		std::replace(p.begin(), p.end(), '\\', '/');
		return p;
	};
	const int sex = female ? 1 : 0;
	files.skeletonNif = toDataPath(it->second.skeletonModel[sex]);
	files.behaviorProject = toDataPath(it->second.behaviorGraph[sex]);
	return files;
}

// ---------------------------------------------------------------------------
// Skin texture resolution for NPC body display
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// ResolveBodyNifPaths — get body/hands/feet NIF paths from NPC skin ARMO
// ---------------------------------------------------------------------------

LeveledListData::BodyNifPaths LeveledListData::ResolveBodyNifPaths(FormId wnamFormId, bool highWeight, bool female, FormId npcRaceFormId) const {
	BodyNifPaths result;
	if (wnamFormId == 0)
		return result;

	auto armoIt = armoCache.find(wnamFormId);
	if (armoIt == armoCache.end()) {
		wxLogMessage("ResolveBodyNifPaths: WNAM ARMO %08X not in cache", wnamFormId);
		return result;
	}

	const std::string suffix = highWeight ? "_1.nif" : "_0.nif";

	// Fill one pass worth of ARMAs with optional race-match requirement. Returns true
	// if all three slots are filled after this pass.
	auto pass = [&](bool requireRaceMatch) -> bool {
		for (lldata::FormId armaId : armoIt->second.armatureIds) {
			auto armaIt = armaCache.find(armaId);
			if (armaIt == armaCache.end())
				continue;

			auto& arma = armaIt->second;
			if (requireRaceMatch && npcRaceFormId != 0) {
				bool match = arma.raceFormId == npcRaceFormId;
				if (!match) {
					for (lldata::FormId r : arma.additionalRaceFormIds) {
						if (r == npcRaceFormId) {
							match = true;
							break;
						}
					}
				}
				if (!match)
					continue;
			}

			const std::string& own = female ? arma.modelFemale : arma.modelMale;
			const std::string& model = !own.empty() ? own : (female ? arma.modelMale : arma.modelFemale);
			if (model.empty())
				continue;

			std::string path = NormalizeMeshPath(model);
			// ARMA model paths can come in two forms:
			// 1. Already weighted: "...femalebody_1.nif" — swap suffix to match
			//    the requested weight variant.
			// 2. Suffix-less: "...femalebody.nif" — the engine appends _0/_1
			//    automatically; do the same here.
			if (path.size() >= 6 && (path.substr(path.size() - 6) == "_1.nif" || path.substr(path.size() - 6) == "_0.nif")) {
				path = path.substr(0, path.size() - 6) + suffix;
			}
			else if (path.size() >= 4 && path.substr(path.size() - 4) == ".nif") {
				path = path.substr(0, path.size() - 4) + suffix;
			}

			if ((arma.bodySlotFlags & (1u << 2)) && result.body.empty()) {
				result.body = path;
				wxLogMessage("ResolveBodyNifPaths: body  -> %s (ARMA %08X race %08X)", path, armaId, arma.raceFormId);
			}
			if ((arma.bodySlotFlags & (1u << 3)) && result.hands.empty()) {
				result.hands = path;
				wxLogMessage("ResolveBodyNifPaths: hands -> %s (ARMA %08X race %08X)", path, armaId, arma.raceFormId);
			}
			if ((arma.bodySlotFlags & (1u << 7)) && result.feet.empty()) {
				result.feet = path;
				wxLogMessage("ResolveBodyNifPaths: feet  -> %s (ARMA %08X race %08X)", path, armaId, arma.raceFormId);
			}
		}
		return !result.body.empty() && !result.hands.empty() && !result.feet.empty();
	};

	// Pass 1: race-matching ARMAs only (matches in-game behavior).
	// Pass 2: any ARMA to fill remaining slots.
	if (npcRaceFormId != 0)
		pass(true);
	pass(false);

	return result;
}

// ---------------------------------------------------------------------------
// Race skin ARMO + NPC body NIF resolution (with race fallback)
// ---------------------------------------------------------------------------

lldata::FormId LeveledListData::GetRaceSkinArmo(const std::string& raceEditorId) const {
	if (raceEditorId.empty())
		return 0;
	auto it = raceByEditorId.find(raceEditorId);
	if (it == raceByEditorId.end())
		return 0;
	auto rit = raceCache.find(it->second);
	if (rit == raceCache.end())
		return 0;
	return rit->second.skinFormId;
}

LeveledListData::EffectiveRace LeveledListData::GetEffectiveNpcRace(const NpcKey& npc) {
	EffectiveRace er;
	if (npc.first.empty())
		return er;

	// Step 1: prefer the latest plugin's RNAM override (all active plugins
	// were loaded eagerly during LoadESP so remappedRace is resolvable at
	// scan time).
	auto ovIt = npcSkinOverrides.find(npc);
	if (ovIt != npcSkinOverrides.end() && ovIt->second.remappedRace != 0) {
		// remappedRace is FormId (uint64_t) — globalPluginIdx lives in the
		// high 16 bits above the local 24-bit id. Anything wider than uint32_t
		// MUST be preserved here; narrowing drops the top byte for any
		// dynamic-master FormID whose globalIdx exceeds 0xFF, and the cache
		// lookup then silently misses.
		FormId fid = ovIt->second.remappedRace;
		auto cacheIt = raceCache.find(fid);
		if (cacheIt != raceCache.end()) {
			er.formId = fid;
			er.editorId = cacheIt->second.editorId;
			er.skinArmoFormId = cacheIt->second.skinFormId;
			wxLogMessage("GetEffectiveNpcRace: NPC '%s' override race %016llX ('%s') skinArmo=%016llX",
						 NpcKeyText(npc),
						 static_cast<unsigned long long>(fid),
						 er.editorId,
						 static_cast<unsigned long long>(er.skinArmoFormId));
			return er;
		}
		wxLogMessage("GetEffectiveNpcRace: NPC '%s' override race %016llX not in raceCache, falling back to vanilla",
					 NpcKeyText(npc),
					 static_cast<unsigned long long>(fid));
	}

	// Step 2: the race recorded by BuildNpcList.
	if (const NPCEntry* entry = FindNpc(npc))
		er.editorId = entry->raceEditorId;
	if (!er.editorId.empty()) {
		auto raceIt = raceByEditorId.find(er.editorId);
		if (raceIt != raceByEditorId.end()) {
			er.formId = raceIt->second;
			auto cacheIt = raceCache.find(er.formId);
			if (cacheIt != raceCache.end())
				er.skinArmoFormId = cacheIt->second.skinFormId;
		}
	}
	return er;
}

std::set<lldata::FormId> LeveledListData::GetEffectiveArmorRaces(FormId npcRaceFormId) const {
	std::set<lldata::FormId> races;
	if (npcRaceFormId == 0)
		return races;
	races.insert(npcRaceFormId);

	auto raceIt = raceCache.find(npcRaceFormId);
	if (raceIt == raceCache.end() || raceIt->second.skinFormId == 0)
		return races;

	auto armoIt = armoCache.find(raceIt->second.skinFormId);
	if (armoIt == armoCache.end())
		return races;

	// Collect every race targeted by any ARMA hanging off the race's skin ARMO.
	// In Skyrim, this is what makes a custom child / variant race compatible
	// with vanilla armor: the skin ARMO references vanilla ARMAs whose RNAMs
	// list NordRace / DefaultRace / etc., so outfits whose ARMAs target those
	// same races are equippable on the custom race in-game.
	for (lldata::FormId armaId : armoIt->second.armatureIds) {
		auto armaIt = armaCache.find(armaId);
		if (armaIt == armaCache.end())
			continue;
		if (armaIt->second.raceFormId != 0)
			races.insert(armaIt->second.raceFormId);
		for (lldata::FormId r : armaIt->second.additionalRaceFormIds)
			races.insert(r);
	}

	// Walk template-armor chain too in case the skin ARMO is an enchanted
	// copy that inherits its ARMAs from a base.
	lldata::FormId tid = armoIt->second.templateId;
	for (int depth = 0; depth < 10 && tid != 0; ++depth) {
		auto tit = armoCache.find(tid);
		if (tit == armoCache.end())
			break;
		for (lldata::FormId armaId : tit->second.armatureIds) {
			auto armaIt = armaCache.find(armaId);
			if (armaIt == armaCache.end())
				continue;
			if (armaIt->second.raceFormId != 0)
				races.insert(armaIt->second.raceFormId);
			for (lldata::FormId r : armaIt->second.additionalRaceFormIds)
				races.insert(r);
		}
		tid = tit->second.templateId;
	}

	return races;
}

std::string LeveledListData::ResolveHeadPartNif(FormId headPartFormId) const {
	auto it = headPartCache.find(headPartFormId);
	if (it == headPartCache.end())
		return {};
	return it->second.model;
}

static const CachedHeadPart* FindHeadPartByEditorId(const std::unordered_map<FormId, CachedHeadPart>& headParts, const std::string& editorId) {
	for (auto& [fid, hp] : headParts) {
		(void)fid;
		if (hp.editorId.size() == editorId.size() && std::equal(hp.editorId.begin(), hp.editorId.end(), editorId.begin(), [](char a, char b) {
				return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
			}))
			return &hp;
	}
	return nullptr;
}

bool LeveledListData::IsHeadPartEditorId(const std::string& editorId) const {
	return FindHeadPartByEditorId(headPartCache, editorId) != nullptr;
}

bool LeveledListData::IsHairHeadPart(const std::string& editorId) const {
	constexpr uint32_t HDPT_TYPE_HAIR = 3;
	const CachedHeadPart* headPart = FindHeadPartByEditorId(headPartCache, editorId);
	return headPart && headPart->type == HDPT_TYPE_HAIR;
}

std::string LeveledListData::RecordKeyText(FormId formId) const {
	std::string plugin = LookupGlobalPluginName(static_cast<uint16_t>((formId >> 24) & 0xFFFFu));
	if (plugin.empty())
		return {};
	return NpcKeyText({ToLower(plugin), static_cast<uint32_t>(formId & 0x00FFFFFFu)});
}

LeveledListData::BodyNifPaths LeveledListData::ResolveNpcBodyNifPaths(const NpcKey& npc, bool highWeight) {
	BodyNifPaths result;
	if (npc.first.empty())
		return result;

	// Effective race honors RNAM overrides from any plugin, not just vanilla data.
	EffectiveRace effRace = GetEffectiveNpcRace(npc);
	const std::string& raceEdid = effRace.editorId;
	FormId npcRaceFid = effRace.formId;
	const NPCEntry* entry = FindNpc(npc);
	const bool female = !entry || entry->isFemale;

	// Primary: NPC's own WNAM. npcSkinOverrides is the load-order-aware winner
	// across every plugin; when an entry exists it is authoritative even when
	// remappedWnam==0 (explicit revert to race default). Only fall back to
	// npcSkinCache (main-ESP master chain) when no override entry exists.
	FormId npcWnam = 0;
	bool haveOverrideEntry = false;
	auto ovIt = npcSkinOverrides.find(npc);
	if (ovIt != npcSkinOverrides.end()) {
		haveOverrideEntry = true;
		npcWnam = ovIt->second.remappedWnam;
	}
	if (npcWnam == 0 && !haveOverrideEntry) {
		auto scIt = npcSkinCache.find(npc);
		if (scIt != npcSkinCache.end())
			npcWnam = scIt->second;
	}
	if (npcWnam != 0)
		result = ResolveBodyNifPaths(npcWnam, highWeight, female, npcRaceFid);

	FormId raceWnam = 0;
	if (result.body.empty() || result.hands.empty() || result.feet.empty()) {
		raceWnam = effRace.skinArmoFormId;
		if (raceWnam != 0) {
			BodyNifPaths rp = ResolveBodyNifPaths(raceWnam, highWeight, female, npcRaceFid);
			if (result.body.empty())
				result.body = rp.body;
			if (result.hands.empty())
				result.hands = rp.hands;
			if (result.feet.empty())
				result.feet = rp.feet;
		}
	}

	wxLogMessage("ResolveNpcBodyNifPaths: NPC '%s' race='%s' raceFID=%016llX npcWNAM=%016llX raceWNAM=%016llX -> body='%s' hands='%s' feet='%s'",
				 NpcKeyText(npc),
				 raceEdid,
				 static_cast<unsigned long long>(npcRaceFid),
				 static_cast<unsigned long long>(npcWnam),
				 static_cast<unsigned long long>(raceWnam),
				 result.body,
				 result.hands,
				 result.feet);

	return result;
}

// ---------------------------------------------------------------------------
// Per-slot skin texture resolution (body / hands / feet)
// ---------------------------------------------------------------------------

namespace {
// Fill `dst` from the ARMA's skin TXST of the actor's sex (NAM1 female, NAM0
// male). That is the TXST the game engine forces onto skin-tinted shapes.
// MO3S/MO2S alt-textures are per-NiTriShape overrides for *non-skin* shapes in
// the worn mesh and must NOT be consulted here. The other sex's TXST is never
// used as a fallback: it belongs to the other sex's model.
bool FillFromArmaTextures(const CachedARMA& arma,
						  const std::unordered_map<lldata::FormId, CachedTXST>& txstCache,
						  bool female,
						  std::array<std::string, 8>& dst) {
	const lldata::FormId skinTexture = female ? arma.skinTextureFemale : arma.skinTextureMale;
	if (skinTexture == 0)
		return false;
	auto it = txstCache.find(skinTexture);
	if (it == txstCache.end())
		return false;
	for (int i = 0; i < 8; ++i)
		if (!it->second.textures[i].empty())
			dst[i] = it->second.textures[i];
	return !dst[0].empty();
}

// Walk an ARMO's ARMA list filling per-slot texture arrays. Prefers race-matching ARMAs.
void FillPartTexturesFromArmo(lldata::FormId armoFid,
							  lldata::FormId npcRaceFid,
							  bool female,
							  const std::unordered_map<lldata::FormId, CachedArmo>& armoCache,
							  const std::unordered_map<lldata::FormId, CachedARMA>& armaCache,
							  const std::unordered_map<lldata::FormId, CachedTXST>& txstCache,
							  LeveledListData::BodyPartTextures& out) {
	if (armoFid == 0)
		return;
	auto armoIt = armoCache.find(armoFid);
	if (armoIt == armoCache.end()) {
		wxLogMessage("FillPartTexturesFromArmo: ARMO %016llX not in cache", static_cast<unsigned long long>(armoFid));
		return;
	}

	wxLogMessage("FillPartTexturesFromArmo: walking ARMO %016llX (%zu ARMAs) raceHint=%016llX",
				 static_cast<unsigned long long>(armoFid),
				 armoIt->second.armatureIds.size(),
				 static_cast<unsigned long long>(npcRaceFid));

	auto tryFill = [&](bool requireRaceMatch) {
		for (lldata::FormId armaId : armoIt->second.armatureIds) {
			auto armaIt = armaCache.find(armaId);
			if (armaIt == armaCache.end()) {
				wxLogMessage("  ARMA %08X not in cache", armaId);
				continue;
			}
			auto& arma = armaIt->second;
			if (requireRaceMatch && npcRaceFid != 0) {
				bool match = arma.raceFormId == npcRaceFid;
				if (!match) {
					for (lldata::FormId r : arma.additionalRaceFormIds) {
						if (r == npcRaceFid) {
							match = true;
							break;
						}
					}
				}
				if (!match)
					continue;
			}

			std::size_t altF = arma.altTexFemale.size();
			std::size_t altM = arma.altTexMale.size();
			wxLogMessage("  ARMA %08X race=%08X slotFlags=%08X altTexF=%zu altTexM=%zu skinTxstF=%08X skinTxstM=%08X",
						 armaId,
						 arma.raceFormId,
						 arma.bodySlotFlags,
						 altF,
						 altM,
						 arma.skinTextureFemale,
						 arma.skinTextureMale);

			if ((arma.bodySlotFlags & (1u << 2)) && out.body[0].empty()) {
				if (FillFromArmaTextures(arma, txstCache, female, out.body))
					wxLogMessage("    body texture set: %s", out.body[0]);
			}
			if ((arma.bodySlotFlags & (1u << 3)) && out.hands[0].empty()) {
				if (FillFromArmaTextures(arma, txstCache, female, out.hands))
					wxLogMessage("    hands texture set: %s", out.hands[0]);
			}
			if ((arma.bodySlotFlags & (1u << 7)) && out.feet[0].empty()) {
				if (FillFromArmaTextures(arma, txstCache, female, out.feet))
					wxLogMessage("    feet texture set: %s", out.feet[0]);
			}
		}
	};

	if (npcRaceFid != 0)
		tryFill(true);
	tryFill(false);
}
} // namespace

LeveledListData::BodyPartTextures LeveledListData::ResolveNpcBodyPartTextures(const NpcKey& npc) {
	BodyPartTextures out;
	if (npc.first.empty())
		return out;

	// Use the effective race (RNAM override-aware) so a plugin that re-races
	// an NPC also redirects which ARMAs the texture chain walks.
	EffectiveRace effRace = GetEffectiveNpcRace(npc);
	const std::string& raceEdid = effRace.editorId;
	FormId npcRaceFid = effRace.formId;
	const NPCEntry* entry = FindNpc(npc);
	const bool female = !entry || entry->isFemale;

	// Pass 1: NPC's own WNAM (from all-plugin scan, remapped to main cache).
	// npcSkinOverrides is built load-order-aware across every plugin in the
	// Data directory, so if an entry exists for this NPC it is THE authoritative
	// last-writer record. An explicit remappedWnam=0 in that entry means the
	// winning plugin reverts to the race default and must NOT fall back to
	// npcSkinCache (which only sees the main-ESP master chain and could still
	// hold a non-zero value from an earlier master override).
	FormId npcWnam = 0;
	bool haveOverrideEntry = false;
	auto ovIt = npcSkinOverrides.find(npc);
	if (ovIt != npcSkinOverrides.end()) {
		haveOverrideEntry = true;
		npcWnam = ovIt->second.remappedWnam;
	}
	if (npcWnam == 0 && !haveOverrideEntry) {
		auto scIt = npcSkinCache.find(npc);
		if (scIt != npcSkinCache.end())
			npcWnam = scIt->second;
	}
	if (npcWnam != 0)
		FillPartTexturesFromArmo(npcWnam, npcRaceFid, female, armoCache, armaCache, txstCache, out);

	// Pass 2: race's default skin ARMO for any slots still empty.
	if (out.body[0].empty() || out.hands[0].empty() || out.feet[0].empty()) {
		FormId raceWnam = effRace.skinArmoFormId;
		if (raceWnam != 0)
			FillPartTexturesFromArmo(raceWnam, npcRaceFid, female, armoCache, armaCache, txstCache, out);
	}

	wxLogMessage("ResolveNpcBodyPartTextures: NPC '%s' race='%s' raceFID=%016llX npcWNAM=%016llX -> body='%s' hands='%s' feet='%s'",
				 NpcKeyText(npc),
				 raceEdid,
				 static_cast<unsigned long long>(npcRaceFid),
				 static_cast<unsigned long long>(npcWnam),
				 out.body[0],
				 out.hands[0],
				 out.feet[0]);
	return out;
}

// ---------------------------------------------------------------------------
// EnsureDynamicMaster — load a non-master plugin's RACE/ARMO/ARMA/TXST records
// its WNAM at an ARMO it also defines) can be resolved.
// ---------------------------------------------------------------------------

uint16_t LeveledListData::EnsureDynamicMaster(const std::string& pluginPath, int masterLoadDepth, bool noClobber) {
	// If this plugin is already loaded (a main-ESP master, the main ESP or a
	// dynamic master), return its existing globalPluginIdx so callers encode
	// FormIDs against the slot where the plugin's records are actually cached.
	// Matched by file name: callers resolve the same plugin to differently
	// spelled paths (directory listing vs. case-insensitive lookup).
	const std::string baseName = pluginPath.substr(pluginPath.find_last_of("/\\") + 1);
	uint16_t loadedIdx = 0;
	if (FindLoadedPlugin(baseName, loadedIdx))
		return loadedIdx;
	// Allocate a new globalPluginIdx slot.
	size_t nextSlot = dynamicMasters.size();
	uint16_t globalIdx = static_cast<uint16_t>(espMasters.size() + 1 + nextSlot);
	if (espMasters.size() + 1 + nextSlot >= kUnmappedSlotBase) {
		wxLogError("EnsureDynamicMaster: plugin space exhausted (%zu plugins loaded), refusing to load %s", espMasters.size() + 1 + nextSlot, pluginPath);
		return 0;
	}
	wxLogMessage("EnsureDynamicMaster: loading '%s' at globalPluginIdx=%u%s", pluginPath, static_cast<unsigned>(globalIdx), noClobber ? " (no-clobber)" : "");
	dynamicMasters.push_back(pluginPath);
	pluginIndexByName[ToLower(baseName)] = globalIdx;
	LoadRecordsFromESP(pluginPath, kLoadedRecordTypes, globalIdx, masterLoadDepth, noClobber);
	return globalIdx;
}

std::string LeveledListData::LookupGlobalPluginName(uint16_t globalIdx) const {
	// Synth-slot fallback: kUnmappedSlotBase | the original (un-remapped)
	// master index inside the source plugin's master list. We never assign
	// these via EnsureDynamicMaster, so they don't map to a real plugin on disk.
	if (globalIdx >= kUnmappedSlotBase)
		return {};
	if (globalIdx < espMasters.size())
		return espMasters[globalIdx];
	// Slot espMasters.size() is reserved for the main ESP itself.
	if (globalIdx == espMasters.size())
		return espFilename;
	size_t di = static_cast<size_t>(globalIdx) - espMasters.size() - 1;
	if (di < dynamicMasters.size()) {
		const std::string& path = dynamicMasters[di];
		auto slash = path.find_last_of("/\\");
		return slash == std::string::npos ? path : path.substr(slash + 1);
	}
	return {};
}

// ---------------------------------------------------------------------------
// FindSkyrimPluginsTxt — locate the user's Skyrim Plugins.txt to honour the
// real load order when lazy-loading override plugins. Without this we'd load
// alphabetically and a late-loading patch could clobber a mod whose override
// the user explicitly placed above it.
//   - Windows:   %LOCALAPPDATA%/Skyrim Special Edition/Plugins.txt
//   - Linux:     <steamapps>/compatdata/489830/pfx/drive_c/users/steamuser/
//                AppData/Local/Skyrim Special Edition/Plugins.txt
// Returns empty string if not found; caller falls back to alphabetical order.
// ---------------------------------------------------------------------------

std::string FindSkyrimPluginsTxt(const std::string& baseDataPath) {
	auto tryPath = [](const std::string& p) -> std::string {
		if (!p.empty() && wxFileName::FileExists(wxString::FromUTF8(p)))
			return p;
		return {};
	};

#ifdef _WIN32
	wxString localAppData;
	if (wxGetEnv("LOCALAPPDATA", &localAppData)) {
		std::string p = localAppData.ToStdString() + "\\Skyrim Special Edition\\Plugins.txt";
		std::string r = tryPath(p);
		if (!r.empty())
			return r;
	}
#endif

	// Linux/Proton: Plugins.txt lives inside the Wine prefix under
	// compatdata/<appid>/pfx/drive_c/users/steamuser/AppData/Local/<game>.
	// Skyrim SE app id is 489830, Skyrim AE = 1716740, Skyrim LE = 72850.
	// We probe every common Steam install location plus an explicit env var
	// override (SKYRIM_PLUGINS_TXT) for users with non-standard setups.
	wxString explicitOverride;
	if (wxGetEnv("SKYRIM_PLUGINS_TXT", &explicitOverride)) {
		std::string r = tryPath(explicitOverride.ToStdString());
		if (!r.empty())
			return r;
	}

	wxString homeWx;
	std::string home;
	if (wxGetEnv("HOME", &homeWx))
		home = homeWx.ToStdString();

	std::vector<std::string> steamRoots;
	if (!home.empty()) {
		steamRoots.push_back(home + "/.steam/steam");
		steamRoots.push_back(home + "/.steam/debian-installation");
		steamRoots.push_back(home + "/.steam/root");
		steamRoots.push_back(home + "/.local/share/Steam");
		steamRoots.push_back(home + "/.var/app/com.valvesoftware.Steam/.local/share/Steam");
	}

	static const std::array<const char*, 3> appIds = {"489830", "1716740", "72850"};
	static const std::array<const char*, 3> gameDirs = {"Skyrim Special Edition", "Skyrim Special Edition GOG", "Skyrim"};

	for (auto& root : steamRoots) {
		for (auto* appId : appIds) {
			for (auto* game : gameDirs) {
				std::string p = root + "/steamapps/compatdata/" + appId + "/pfx/drive_c/users/steamuser/AppData/Local/" + game + "/Plugins.txt";
				std::string r = tryPath(p);
				if (!r.empty())
					return r;
			}
		}
	}

	// Fallback: walk up from baseDataPath to find a sibling compatdata path
	// (covers custom install dirs that still follow the standard layout).
	if (!baseDataPath.empty()) {
		std::string base = baseDataPath;
		while (!base.empty() && (base.back() == '/' || base.back() == '\\'))
			base.pop_back();
		for (int strip = 0; strip < 5 && !base.empty(); ++strip) {
			auto pos = base.find_last_of("/\\");
			if (pos == std::string::npos)
				break;
			base = base.substr(0, pos);
			for (auto* appId : appIds) {
				for (auto* game : gameDirs) {
					std::string p = base + "/compatdata/" + appId + "/pfx/drive_c/users/steamuser/AppData/Local/" + game + "/Plugins.txt";
					std::string r = tryPath(p);
					if (!r.empty())
						return r;
				}
			}
		}
	}

	return {};
}

// ---------------------------------------------------------------------------
// LoadAllActivePlugins — load the rest of the active load order after the
// main ESP's master chain, so every ARMO/ARMA/TXST/OTFT/LVLI/RACE/NPC_ record
// is resolvable from cache. The plugins are read in load order without
// overwriting the cache: the main ESP and its master chain keep their records.
// Plugins that aren't active aren't part of the game's load order and are not
// loaded.
// ---------------------------------------------------------------------------

void LeveledListData::LoadAllActivePlugins() {
	if (baseDataPath.empty()) {
		wxLogError("LoadAllActivePlugins: no game data folder");
		return;
	}

	int considered = 0;
	int loaded = 0;
	int failed = 0;
	for (auto& plugin : GetEngineLoadOrder()) {
		uint16_t globalIdx = 0;
		if (FindLoadedPlugin(plugin.name, globalIdx))
			continue;
		++considered;
		const std::string path = PluginPath(plugin.name);
		if (!path.empty() && EnsureDynamicMaster(path, /*masterLoadDepth*/ 0, /*noClobber*/ true) != 0)
			++loaded;
		else {
			wxLogError("LoadAllActivePlugins: failed to load %s", plugin.name);
			++failed;
		}
	}

	wxLogMessage("LoadAllActivePlugins: considered %d active plugins; loaded %d, failed %d", considered, loaded, failed);
}

// ---------------------------------------------------------------------------
// Engine load order and records
// ---------------------------------------------------------------------------

namespace {

// The record types CacheEngineRecords keeps; the loaders read them in addition to their own.
const std::set<std::string> kEngineRecordTypes = {"KYWD", "FACT", "CLAS", "CSTY", "VTYP", "RACE", "NPC_", "ARMO", "WTHR", "CLMT", "WRLD", "IMGS"};

// TES4 record flags of a plugin file; false if it isn't one.
bool ReadPluginFlags(const std::string& path, uint32_t& flags) {
	std::ifstream file(path, std::ios::binary);
	char header[12];
	if (!file.read(header, sizeof(header)) || std::string(header, 4) != "TES4")
		return false;
	flags = static_cast<uint32_t>(static_cast<unsigned char>(header[8])) | (static_cast<uint32_t>(static_cast<unsigned char>(header[9])) << 8) |
			(static_cast<uint32_t>(static_cast<unsigned char>(header[10])) << 16) | (static_cast<uint32_t>(static_cast<unsigned char>(header[11])) << 24);
	return true;
}

uint32_t ReadU32(const esp::Subrecord* subrecord, size_t offset = 0) {
	if (!subrecord || subrecord->data.size() < offset + 4)
		return 0;
	uint32_t value;
	std::memcpy(&value, subrecord->data.data() + offset, sizeof(value));
	return value;
}

} // namespace

const std::vector<EnginePlugin>& LeveledListData::GetEngineLoadOrder() {
	if (engineLoadOrderBuilt)
		return engineLoadOrder;
	if (baseDataPath.empty()) {
		wxLogError("LeveledListData: Engine load order: no game data folder");
		return engineLoadOrder;
	}
	engineLoadOrderBuilt = true;

	// Plugin files of the Data folder by lower-case name.
	std::unordered_map<std::string, std::string> files;
	std::error_code error;
	for (std::filesystem::directory_iterator it(std::filesystem::path(baseDataPath), error), end; !error && it != end; it.increment(error)) {
		const std::string name = it->path().filename().string();
		const std::string ext = ToLower(it->path().extension().string());
		if (ext == ".esp" || ext == ".esm" || ext == ".esl")
			files[ToLower(name)] = name;
	}
	if (error)
		wxLogError("LeveledListData: Engine load order: can't list '%s': %s", baseDataPath, error.message());

	std::vector<std::string> names;
	std::unordered_set<std::string> listed;
	std::unordered_set<std::string> official;
	auto add = [&](std::string name, bool isOfficial) {
		while (!name.empty() && (name.back() == '\r' || name.back() == ' '))
			name.pop_back();
		auto file = files.find(ToLower(name));
		if (file != files.end() && listed.insert(file->first).second) {
			names.push_back(file->second);
			if (isOfficial)
				official.insert(file->first);
		}
	};

	static const char* baseGame[] = {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"};
	for (const char* name : baseGame)
		add(name, true);

	std::filesystem::path dataFolder(baseDataPath);
	if (!dataFolder.has_filename())
		dataFolder = dataFolder.parent_path();
	const std::string ccc = ResolveCaseInsensitive(dataFolder.parent_path().string() + "/", "Skyrim.ccc");
	if (!ccc.empty()) {
		std::ifstream file(ccc);
		std::string line;
		while (std::getline(file, line))
			add(line, true);
	}

	const std::string pluginsTxt = FindSkyrimPluginsTxt(baseDataPath);
	if (pluginsTxt.empty())
		wxLogError("LeveledListData: Engine load order: Plugins.txt not found; only the base game's and Creation Club plugins are active");
	else {
		std::ifstream file(pluginsTxt);
		std::string line;
		while (std::getline(file, line)) {
			if (!line.empty() && line.front() == '*')
				add(line.substr(1), false);
		}
	}

	// Master files load before the others.
	struct Entry {
		std::string name;
		bool master = false;
		bool light = false;
	};
	std::vector<Entry> entries;
	for (auto& name : names) {
		uint32_t flags = 0;
		if (!ReadPluginFlags(baseDataPath + (baseDataPath.back() == '/' || baseDataPath.back() == '\\' ? "" : "/") + name, flags)) {
			wxLogError("LeveledListData: Engine load order: '%s' is no plugin; it is left out", name);
			continue;
		}
		const std::string ext = ToLower(std::filesystem::path(name).extension().string());
		entries.push_back({name, (flags & 0x1) != 0 || ext == ".esm" || ext == ".esl", (flags & 0x200) != 0 || ext == ".esl"});
	}
	std::stable_partition(entries.begin(), entries.end(), [](const Entry& entry) { return entry.master; });

	uint32_t nextIndex = 0;
	uint32_t nextLightIndex = 0;
	size_t lightCount = 0;
	for (auto& entry : entries) {
		EnginePlugin plugin;
		plugin.name = entry.name;
		plugin.light = entry.light;
		plugin.official = official.count(ToLower(entry.name)) != 0;
		if (entry.light) {
			if (nextLightIndex > 0xFFF) {
				wxLogError("LeveledListData: Engine load order: more than 4096 light plugins; '%s' is left out", entry.name);
				continue;
			}
			plugin.index = 0xFE;
			plugin.lightIndex = static_cast<uint16_t>(nextLightIndex++);
			lightCount++;
		}
		else {
			if (nextIndex > 0xFD) {
				wxLogError("LeveledListData: Engine load order: more than 254 plugins; '%s' is left out", entry.name);
				continue;
			}
			plugin.index = static_cast<uint8_t>(nextIndex++);
		}
		enginePluginByName[ToLower(plugin.name)] = engineLoadOrder.size();
		engineLoadOrder.push_back(std::move(plugin));
	}
	wxLogMessage("LeveledListData: Engine load order: %zu plugins (%zu light)", engineLoadOrder.size(), lightCount);
	return engineLoadOrder;
}

uint32_t LeveledListData::EngineFormId(const std::string& plugin, uint32_t localFormId) {
	GetEngineLoadOrder();
	auto it = enginePluginByName.find(ToLower(plugin));
	if (it == enginePluginByName.end())
		return 0;
	const EnginePlugin& p = engineLoadOrder[it->second];
	if (p.light)
		return 0xFE000000u | (static_cast<uint32_t>(p.lightIndex) << 12) | (localFormId & 0xFFFu);
	return (static_cast<uint32_t>(p.index) << 24) | (localFormId & 0x00FFFFFFu);
}

uint32_t LeveledListData::EngineFormId(FormId formId) {
	const std::string plugin = LookupGlobalPluginName(FormIdPlugin(formId));
	return plugin.empty() ? 0 : EngineFormId(plugin, FormIdLocal(formId));
}

const EngineRecord* LeveledListData::FindEngineRecord(uint32_t engineFormId) const {
	auto it = engineRecords.find(engineFormId);
	return it != engineRecords.end() ? &it->second.record : nullptr;
}

uint32_t LeveledListData::FindEngineKeyword(const std::string& editorId) const {
	auto it = engineKeywords.find(ToLower(editorId));
	return it != engineKeywords.end() ? it->second.second : 0;
}

void LeveledListData::CacheEngineRecords(const esp::ESPReader& reader) {
	GetEngineLoadOrder();
	auto self = enginePluginByName.find(ToLower(reader.GetFilename()));
	if (self == enginePluginByName.end())
		return; // the engine doesn't load the plugin
	const size_t rank = self->second;

	const auto& masters = reader.GetMasters();
	auto toEngine = [&](uint32_t fid) -> uint32_t {
		const size_t topByte = fid >> 24;
		return EngineFormId(topByte < masters.size() ? masters[topByte] : reader.GetFilename(), fid);
	};

	// Localized names whose strings are only in the archives.
	const std::unordered_map<uint32_t, std::string>* strings = nullptr;
	if (reader.IsLocalized() && reader.GetStringTable().empty()) {
		auto& table = engineStrings[ToLower(reader.GetFilename())];
		if (table.empty()) {
			table = LoadStringsFromBSA(reader.GetFilename());
			if (table.empty())
				wxLogWarning("LeveledListData: %s is localized and has no .STRINGS file (loose or in an archive); the names of its records are empty for the engine records", reader.GetFilename());
		}
		strings = &table;
	}
	auto fullName = [&](const esp::Record& rec) -> std::string {
		if (!strings)
			return reader.ResolveFullName(rec);
		auto* full = rec.GetSubrecord("FULL");
		if (!full || full->data.size() < 4)
			return {};
		auto it = strings->find(ReadU32(full));
		return it != strings->end() ? it->second : std::string();
	};

	for (auto& [localId, rec] : reader.GetRecords()) {
		if (!kEngineRecordTypes.count(rec.type) || (rec.flags & 0x20) != 0)
			continue;
		const uint32_t formId = toEngine(rec.formId);
		if (formId == 0)
			continue;
		auto existing = engineRecords.find(formId);
		if (existing != engineRecords.end() && existing->second.rank > rank)
			continue;

		EngineRecord record;
		record.type = rec.type;
		record.formId = formId;
		record.editorId = rec.EditorId();
		// Overrides written by the Creation Kit can lack the editor ID; the engine keeps the record's.
		if (record.editorId.empty() && existing != engineRecords.end())
			record.editorId = existing->second.record.editorId;
		if (rec.type == "NPC_" || rec.type == "RACE" || rec.type == "ARMO")
			record.fullName = fullName(rec);
		if (auto* kwda = rec.GetSubrecord("KWDA")) {
			for (size_t offset = 0; offset + 4 <= kwda->data.size(); offset += 4) {
				if (uint32_t keyword = toEngine(ReadU32(kwda, offset)))
					record.keywords.push_back(keyword);
			}
		}
		if (rec.type == "RACE")
			record.flags = ReadU32(rec.GetSubrecord("DATA"), 32);
		else if (rec.type == "NPC_") {
			record.flags = ReadU32(rec.GetSubrecord("ACBS"));
			auto reference = [&](const char* type) {
				const uint32_t fid = ReadU32(rec.GetSubrecord(type));
				return fid ? toEngine(fid) : 0;
			};
			record.race = reference("RNAM");
			record.voiceType = reference("VTCK");
			record.combatStyle = reference("ZNAM");
			record.npcClass = reference("CNAM");
			if (auto* nam7 = rec.GetSubrecord("NAM7"); nam7 && nam7->data.size() >= 4)
				std::memcpy(&record.weight, nam7->data.data(), sizeof(record.weight));
			for (auto* snam : rec.GetSubrecords("SNAM")) {
				if (snam->data.size() < 5)
					continue;
				if (uint32_t faction = toEngine(ReadU32(snam)))
					record.factions.emplace_back(faction, static_cast<int8_t>(snam->data[4]));
			}
		}
		else if (rec.type == "ARMO") {
			auto* bod2 = rec.GetSubrecord("BOD2");
			record.bipedSlots = ReadU32(bod2 ? bod2 : rec.GetSubrecord("BODT"));
		}
		else if (rec.type == "WTHR") {
			if (auto* nam0 = rec.GetSubrecord("NAM0"))
				record.colors = nam0->data;
			for (auto* dalc : rec.GetSubrecords("DALC"))
				record.directionalAmbient.push_back(dalc->data);
			if (auto* imsp = rec.GetSubrecord("IMSP")) {
				for (size_t offset = 0; offset + 4 <= imsp->data.size(); offset += 4) {
					const uint32_t fid = ReadU32(imsp, offset);
					record.imageSpaces.push_back(fid ? toEngine(fid) : 0);
				}
			}
		}
		else if (rec.type == "IMGS") {
			if (auto* hnam = rec.GetSubrecord("HNAM"))
				record.hdr = hnam->data;
		}
		else if (rec.type == "CLMT") {
			if (auto* tnam = rec.GetSubrecord("TNAM"))
				record.timing = tnam->data;
		}
		else if (rec.type == "WRLD") {
			const uint32_t fid = ReadU32(rec.GetSubrecord("CNAM"));
			record.climate = fid ? toEngine(fid) : 0;
		}

		if (rec.type == "KYWD" && !record.editorId.empty()) {
			auto& keyword = engineKeywords[ToLower(record.editorId)];
			if (keyword.second == 0 || keyword.first <= rank)
				keyword = {rank, formId};
		}
		engineRecords[formId] = {rank, std::move(record)};
	}
}

} // namespace lldata
