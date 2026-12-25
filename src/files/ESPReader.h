/*
 * Skyrim SE/AE ESP/ESM binary reader.
 *
 * Reads ARMO, LVLI, OTFT records from Skyrim mod ESPs.
 * Supports compressed records (zlib) used by Skyrim SE/AE.
 *
 * Ported from modular-leveled-lists/molli/esp_reader.py.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace esp {

// ---------------------------------------------------------------------------
// Low-level record structures
// ---------------------------------------------------------------------------

struct Subrecord {
	std::string type; // 4-char type code
	std::vector<uint8_t> data;
};

struct Record {
	std::string type;
	uint32_t dataSize = 0;
	uint32_t flags = 0;
	uint32_t formId = 0;
	uint16_t timestamp = 0;
	uint16_t versionControl = 0;
	uint16_t internalVersion = 0;
	std::vector<Subrecord> subrecords;

	bool IsCompressed() const { return (flags & 0x00040000) != 0; }

	std::string EditorId() const;
	std::string FullName() const;

	std::vector<const Subrecord*> GetSubrecords(const std::string& srType) const;
	const Subrecord* GetSubrecord(const std::string& srType) const;
};

struct GroupHeader {
	uint8_t label[4]{};
	uint32_t groupSize = 0;
	uint32_t groupType = 0;
	uint16_t timestamp = 0;
	uint16_t versionControl = 0;
};

// ---------------------------------------------------------------------------
// Parsed record types
// ---------------------------------------------------------------------------

struct ArmorRecord {
	uint32_t formId = 0;
	std::string editorId;
	std::string fullName;
	float armorRating = 0.0f;
	std::string armorType; // "Light Armor", "Heavy Armor", "Clothing"
	std::optional<uint32_t> enchantmentId;
	uint16_t enchantAmount = 0;
	std::optional<uint32_t> templateId;
	uint32_t bodySlotFlags = 0;
	std::vector<uint32_t> keywords;
	uint32_t value = 0;
	float weight = 0.0f;
	std::string modelFemale; // MOD2 path
	std::string modelMale;	 // MOD4 path
	std::vector<uint32_t> armatureIds;
	uint32_t raceId = 0x00019; // DefaultRace

	std::vector<int> BodySlots() const;
};

struct AlternateTexture {
	std::string shapeName;	   // 3D shape name in the NIF
	uint32_t texSetFormId = 0; // TXST FormID
	uint32_t index3D = 0;	   // 3D index
};

struct ArmorAddonRecord {
	uint32_t formId = 0;
	std::string editorId;
	std::string modelMale;	 // MOD2 — male 3rd person worn mesh
	std::string modelFemale; // MOD3 — female 3rd person worn mesh
	uint32_t bodySlotFlags = 0;
	uint8_t priorityMale = 0;					// DNAM — of addons on the same slot, the one with the higher priority is drawn
	uint8_t priorityFemale = 0;
	uint32_t raceId = 0x00019;					// RNAM — primary race
	std::vector<uint32_t> additionalRaces;		// MODL — additional RACE FormIDs this ARMA also applies to
	std::vector<AlternateTexture> altTexFemale; // MO3S — female model alternate textures
	std::vector<AlternateTexture> altTexMale;	// MO2S — male model alternate textures
	// NAM0 / NAM1: a single TXST FormID applied to every shape in the worn
	// model (the "skin texture" assignment that ESP/ESL mods commonly use to
	// give an NPC a custom body texture without authoring per-shape MO3S/MO2S).
	uint32_t skinTextureMale = 0;	// NAM0 — male model skin texture (TXST FormID)
	uint32_t skinTextureFemale = 0; // NAM1 — female model skin texture (TXST FormID)
};

struct TextureSetRecord {
	uint32_t formId = 0;
	std::string editorId;
	std::string textures[8]; // TX00-TX07: diffuse, normal, glow, parallax, env, envMask, multilayer, specular
};

struct LeveledItemEntry {
	uint32_t reference = 0;
	uint16_t level = 0;
	uint16_t count = 0;
};

struct LeveledItemRecord {
	uint32_t formId = 0;
	std::string editorId;
	uint8_t flags = 0;
	uint8_t chanceNone = 0;
	std::optional<uint32_t> globalId;
	std::vector<LeveledItemEntry> entries;
};

struct OutfitRecord {
	uint32_t formId = 0;
	std::string editorId;
	std::vector<uint32_t> items;
};

struct NPCRecord {
	uint32_t formId = 0;
	std::string editorId;
	std::string fullName;
	uint32_t wnamFormId = 0;		  // WNAM: skin/worn armor FormID (0 = use race default)
	uint32_t raceFormId = 0;		  // RNAM: race FormID
	uint32_t defaultOutfitFormId = 0; // DOFT: default outfit (OTFT FormID; 0 = none)
	uint32_t templateFormId = 0;	  // TPLT: template (NPC_ or LVLN FormID; 0 = none)
	uint16_t templateFlags = 0;		  // ACBS template flags: which data comes from the template (0x01 = traits)
	bool isFemale = false;			  // ACBS flags bit 0 — set when NPC is female
	// QNAM — 3 floats (R,G,B) texture lighting / face tint color
	bool hasQnam = false;
	float qnamR = 1.0f;
	float qnamG = 1.0f;
	float qnamB = 1.0f;
	std::vector<uint32_t> headParts; // PNAM entries
};

struct HeadPartRecord {
	uint32_t formId = 0;
	std::string editorId;
	std::string model; // NAM1 path
	uint32_t type = 0; // PNAM: 0=Misc, 1=Face, 2=Eyes, 3=Hair, 4=Beard, 5=Brows, 6=Scars
};

struct RaceRecord {
	uint32_t formId = 0;
	std::string editorId;
	uint32_t skinFormId = 0; // WNAM: default skin ARMO for this race
	// Index 0 = male, 1 = female. Paths are relative to meshes/.
	std::string skeletonModel[2]; // ANAM after the MNAM / FNAM markers before NAM1
	std::string behaviorGraph[2]; // MODL after the MNAM / FNAM markers following NAM3
};

// ---------------------------------------------------------------------------
// ESP Reader
// ---------------------------------------------------------------------------

class ESPReader {
public:
	bool Load(const std::string& filepath, const std::set<std::string>& recordTypes = {});

	std::vector<ArmorRecord> GetArmors() const;
	std::vector<ArmorAddonRecord> GetArmorAddons() const;
	std::vector<TextureSetRecord> GetTextureSets() const;
	std::vector<LeveledItemRecord> GetLeveledItems() const;
	std::vector<OutfitRecord> GetOutfits() const;
	std::vector<NPCRecord> GetNPCs() const;
	std::vector<RaceRecord> GetRaces() const;
	std::vector<HeadPartRecord> GetHeadParts() const;

	const std::unordered_map<uint32_t, Record>& GetRecords() const { return records; }

	// A FormID of this plugin as the game reads it: a file index above the
	// master count is the plugin's own index. The parsed records hold FormIDs
	// read this way.
	uint32_t GameFormId(uint32_t formId) const;
	// The FormIDs with a file index above the master count that GameFormId read, as stored.
	const std::set<uint32_t>& GetInvalidFormIds() const { return invalidFormIds; }

	const Record* GetRecordByFormId(uint32_t formId) const;
	std::pair<std::string, uint32_t> ResolveFormId(uint32_t localFormId) const;

	const std::vector<std::string>& GetMasters() const { return masters; }
	const std::string& GetFilename() const { return filename; }

	// Localization. If the ESP's TES4 header has the Localized flag set, FULL and similar
	// subrecords are 4-byte lstring indices resolved through the matching .STRINGS file.
	bool IsLocalized() const { return localized; }
	const std::unordered_map<uint32_t, std::string>& GetStringTable() const { return stringTable; }

	// Override the string table (e.g., loaded from a BSA archive when no loose
	// .STRINGS file exists next to the ESP).
	void SetStringTable(std::unordered_map<uint32_t, std::string> table) { stringTable = std::move(table); }

	// Parse a raw .STRINGS / .DLSTRINGS / .ILSTRINGS buffer into an id→text map.
	// lengthPrefixed=false for .STRINGS (NUL-terminated), true for .DL/ILSTRINGS (length-prefixed).
	static std::unordered_map<uint32_t, std::string> ParseStringsBuffer(const uint8_t* data, size_t len, bool lengthPrefixed);

	// Read just the master list (MAST subrecords) from a plugin's TES4 header.
	// Cheap: stops after the header, doesn't sweep the rest of the file.
	// Returns an empty vector on I/O or format error.
	static std::vector<std::string> ReadPluginMasters(const std::string& filepath);

	// Resolve a possibly-localized FULL subrecord to its human-readable string.
	// Handles both 4-byte lstring indices (localized ESPs) and inline strings.
	std::string ResolveFullName(const Record& rec) const;

	uint32_t GetNextObjectId() const { return nextObjectId; }

private:
	std::unordered_map<uint32_t, Record> records;
	std::unordered_map<std::string, std::vector<uint32_t>> recordsByType; // type -> formId list
	std::vector<std::string> masters;
	mutable std::set<uint32_t> invalidFormIds;
	std::string filename;
	uint32_t nextObjectId = 0x800;

	bool localized = false;
	std::unordered_map<uint32_t, std::string> stringTable; // lstring id → UTF-8 text
};

} // namespace esp
