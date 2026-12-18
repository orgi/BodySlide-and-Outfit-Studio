/*
 * Skyrim SE/AE plugin editor.
 */

#include "ESPEditor.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

#include <zlib.h>

namespace esp {

namespace {

constexpr uint32_t kCompressedFlag = 0x00040000;
constexpr uint32_t kLightFlag = 0x00000200;
constexpr uint16_t kFormVersion = 44; // Skyrim Special Edition

template<typename T>
T ReadLE(const uint8_t* p) {
	T value;
	std::memcpy(&value, p, sizeof(T));
	return value;
}

template<typename T>
void WriteLE(std::vector<uint8_t>& out, T value) {
	const uint8_t* p = reinterpret_cast<const uint8_t*>(&value);
	out.insert(out.end(), p, p + sizeof(T));
}

template<typename T>
void PatchLE(std::vector<uint8_t>& out, size_t offset, T value) {
	std::memcpy(out.data() + offset, &value, sizeof(T));
}

std::string Lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

std::string HexId(uint32_t id) {
	char buf[12];
	std::snprintf(buf, sizeof(buf), "%08X", id);
	return buf;
}

bool ParseSubrecords(const uint8_t* data, size_t size, std::vector<Subrecord>& out, std::string& error) {
	size_t pos = 0;
	bool extended = false;
	uint32_t extendedSize = 0;
	while (pos < size) {
		if (pos + 6 > size) {
			error = "truncated subrecord header";
			return false;
		}
		std::string type(reinterpret_cast<const char*>(data + pos), 4);
		uint32_t length = ReadLE<uint16_t>(data + pos + 4);
		pos += 6;
		if (type == "XXXX") {
			if (length != 4 || pos + 4 > size) {
				error = "bad XXXX subrecord";
				return false;
			}
			extendedSize = ReadLE<uint32_t>(data + pos);
			extended = true;
			pos += 4;
			continue;
		}
		if (extended) {
			length = extendedSize;
			extended = false;
		}
		if (pos + length > size) {
			error = "subrecord " + type + " runs past the end of the record";
			return false;
		}
		Subrecord sr;
		sr.type = type;
		sr.data.assign(data + pos, data + pos + length);
		out.push_back(std::move(sr));
		pos += length;
	}
	return true;
}

void WriteSubrecords(std::vector<uint8_t>& out, const std::vector<Subrecord>& subrecords) {
	for (auto& sr : subrecords) {
		if (sr.data.size() > 0xFFFF) {
			out.insert(out.end(), {'X', 'X', 'X', 'X'});
			WriteLE<uint16_t>(out, 4);
			WriteLE<uint32_t>(out, static_cast<uint32_t>(sr.data.size()));
			out.insert(out.end(), sr.type.begin(), sr.type.begin() + 4);
			WriteLE<uint16_t>(out, 0);
		}
		else {
			out.insert(out.end(), sr.type.begin(), sr.type.begin() + 4);
			WriteLE<uint16_t>(out, static_cast<uint16_t>(sr.data.size()));
		}
		out.insert(out.end(), sr.data.begin(), sr.data.end());
	}
}

void WriteRecord(std::vector<uint8_t>& out, const Record& record, uint16_t unknown) {
	std::vector<uint8_t> body;
	WriteSubrecords(body, record.subrecords);
	out.insert(out.end(), record.type.begin(), record.type.begin() + 4);
	WriteLE<uint32_t>(out, static_cast<uint32_t>(body.size()));
	WriteLE<uint32_t>(out, record.flags & ~kCompressedFlag);
	WriteLE<uint32_t>(out, record.formId);
	WriteLE<uint16_t>(out, record.timestamp);
	WriteLE<uint16_t>(out, record.versionControl);
	WriteLE<uint16_t>(out, record.internalVersion);
	WriteLE<uint16_t>(out, unknown);
	out.insert(out.end(), body.begin(), body.end());
}

// The order of the top-level groups the Creation Kit writes.
const std::vector<std::string> kGroupOrder = {
	"GMST", "KYWD", "LCRT", "AACT", "TXST", "GLOB", "CLAS", "FACT", "HDPT", "HAIR", "EYES", "RACE", "SOUN", "ASPC", "MGEF", "SCPT", "LTEX", "ENCH", "SPEL",
	"SCRL", "ACTI", "TACT", "ARMO", "BOOK", "CONT", "DOOR", "INGR", "LIGH", "MISC", "APPA", "STAT", "SCOL", "MSTT", "PWAT", "GRAS", "TREE", "CLDC", "FLOR",
	"FURN", "WEAP", "AMMO", "NPC_", "LVLN", "KEYM", "ALCH", "IDLM", "COBJ", "PROJ", "HAZD", "SLGM", "LVLI", "WTHR", "CLMT", "SPGD", "RFCT", "REGN", "NAVI",
	"CELL", "WRLD", "DIAL", "QUST", "IDLE", "PACK", "CSTY", "LSCR", "LVSP", "ANIO", "WATR", "EFSH", "EXPL", "DEBR", "IMGS", "IMAD", "FLST", "PERK", "BPTD",
	"ADDN", "AVIF", "CAMS", "CPTH", "VTYP", "MATT", "IPCT", "IPDS", "ARMA", "ECZN", "LCTN", "MESG", "RGDL", "DOBJ", "LGTM", "MUSC", "FSTP", "FSTS", "SMBN",
	"SMQN", "SMEN", "DLBR", "MUST", "DLVW", "WOOP", "SHOU", "EQUP", "RELA", "SCEN", "ASTP", "OTFT", "ARTO", "MATO", "MOVT", "SNDR", "DUAL", "SNCT", "SOPM",
	"COLL", "CLFM", "REVB", "LENS", "VOLI"};

size_t GroupRank(const std::string& label) {
	auto it = std::find(kGroupOrder.begin(), kGroupOrder.end(), label);
	return static_cast<size_t>(it - kGroupOrder.begin());
}

// ---------------------------------------------------------------------------
// FormID fields
// ---------------------------------------------------------------------------

using Visitor = std::function<void(uint32_t&)>;

// Reads through a subrecord's data, visiting FormIDs on the way.
class Cursor {
public:
	explicit Cursor(std::vector<uint8_t>& data)
		: data_(data) {}
	bool Skip(size_t n) {
		if (pos_ + n > data_.size())
			return false;
		pos_ += n;
		return true;
	}
	template<typename T>
	bool Read(T& value) {
		if (pos_ + sizeof(T) > data_.size())
			return false;
		value = ReadLE<T>(data_.data() + pos_);
		pos_ += sizeof(T);
		return true;
	}
	bool FormId(const Visitor& visit) {
		uint32_t value = 0;
		if (!Read(value))
			return false;
		if (value != 0) {
			visit(value);
			std::memcpy(data_.data() + pos_ - 4, &value, 4);
		}
		return true;
	}
	bool WString() {
		uint16_t length = 0;
		return Read(length) && Skip(length);
	}
	bool AtEnd() const { return pos_ == data_.size(); }

private:
	std::vector<uint8_t>& data_;
	size_t pos_ = 0;
};

bool VisitAt(Subrecord& sr, size_t offset, const Visitor& visit) {
	if (sr.data.size() < offset + 4)
		return false;
	uint32_t value = ReadLE<uint32_t>(sr.data.data() + offset);
	if (value != 0) {
		visit(value);
		std::memcpy(sr.data.data() + offset, &value, 4);
	}
	return true;
}

// MO2S..MO5S, DMDS: count, then per entry the 3D name, the TXST and the 3D index.
bool VisitAlternateTextures(Subrecord& sr, const Visitor& visit) {
	Cursor cursor(sr.data);
	uint32_t count = 0;
	if (!cursor.Read(count))
		return false;
	for (uint32_t i = 0; i < count; ++i) {
		uint32_t nameLength = 0;
		if (!cursor.Read(nameLength) || !cursor.Skip(nameLength) || !cursor.FormId(visit) || !cursor.Skip(4))
			return false;
	}
	return cursor.AtEnd();
}

// VMAD of records without script fragments: the scripts and their properties.
bool VisitScripts(Subrecord& sr, const Visitor& visit) {
	Cursor cursor(sr.data);
	int16_t version = 0;
	int16_t objectFormat = 0;
	uint16_t scriptCount = 0;
	if (!cursor.Read(version) || !cursor.Read(objectFormat) || !cursor.Read(scriptCount))
		return false;
	if (objectFormat != 1 && objectFormat != 2)
		return false;
	// An object property: FormID, alias, unused (format 1) or unused, alias, FormID (format 2).
	auto object = [&]() { return objectFormat == 1 ? cursor.FormId(visit) && cursor.Skip(4) : cursor.Skip(4) && cursor.FormId(visit); };
	for (uint16_t s = 0; s < scriptCount; ++s) {
		uint16_t propertyCount = 0;
		if (!cursor.WString() || (version >= 4 && !cursor.Skip(1)) || !cursor.Read(propertyCount))
			return false;
		for (uint16_t p = 0; p < propertyCount; ++p) {
			uint8_t type = 0;
			if (!cursor.WString() || !cursor.Read(type) || (version >= 4 && !cursor.Skip(1)))
				return false;
			bool ok = true;
			switch (type) {
				case 1: ok = object(); break;
				case 2: ok = cursor.WString(); break;
				case 3:
				case 4: ok = cursor.Skip(4); break;
				case 5: ok = cursor.Skip(1); break;
				case 11:
				case 12:
				case 13:
				case 14:
				case 15: {
					uint32_t count = 0;
					ok = cursor.Read(count);
					for (uint32_t i = 0; ok && i < count; ++i)
						ok = type == 11 ? object() : type == 12 ? cursor.WString() : cursor.Skip(type == 15 ? 1 : 4);
					break;
				}
				default: return false;
			}
			if (!ok)
				return false;
		}
	}
	return cursor.AtEnd();
}

enum class Field {
	None,			  // no FormIDs
	FormId,			  // a FormID at the start
	FormIdArray,	  // FormIDs only
	AlternateTextures,
	Scripts,		  // VMAD
	Destruction,	  // DSTD: explosion and debris
	Attack,			  // ATKD: attack spell and attack type
	ItemExtra		  // COED: owner, then a global variable or a rank
};

using Layout = std::map<std::string, Field>;

const std::map<std::string, Layout>& Layouts() {
	static const std::map<std::string, Layout> layouts = {
		{"TXST",
		 {{"EDID", Field::None}, {"OBND", Field::None}, {"TX00", Field::None}, {"TX01", Field::None}, {"TX02", Field::None}, {"TX03", Field::None},
		  {"TX04", Field::None}, {"TX05", Field::None}, {"TX06", Field::None}, {"TX07", Field::None}, {"DODT", Field::None}, {"DNAM", Field::None}}},
		{"ARMA",
		 {{"EDID", Field::None},
		  {"BODT", Field::None},
		  {"BOD2", Field::None},
		  {"RNAM", Field::FormId},
		  {"DNAM", Field::None},
		  {"MOD2", Field::None},
		  {"MO2T", Field::None},
		  {"MO2S", Field::AlternateTextures},
		  {"MOD3", Field::None},
		  {"MO3T", Field::None},
		  {"MO3S", Field::AlternateTextures},
		  {"MOD4", Field::None},
		  {"MO4T", Field::None},
		  {"MO4S", Field::AlternateTextures},
		  {"MOD5", Field::None},
		  {"MO5T", Field::None},
		  {"MO5S", Field::AlternateTextures},
		  {"NAM0", Field::FormId},
		  {"NAM1", Field::FormId},
		  {"NAM2", Field::FormId},
		  {"NAM3", Field::FormId},
		  {"MODL", Field::FormId},
		  {"SNDD", Field::FormId},
		  {"ONAM", Field::FormId}}},
		{"ARMO",
		 {{"EDID", Field::None},
		  {"VMAD", Field::Scripts},
		  {"OBND", Field::None},
		  {"FULL", Field::None},
		  {"EITM", Field::FormId},
		  {"EAMT", Field::None},
		  {"MOD2", Field::None},
		  {"MO2T", Field::None},
		  {"MO2S", Field::AlternateTextures},
		  {"ICON", Field::None},
		  {"MICO", Field::None},
		  {"MOD4", Field::None},
		  {"MO4T", Field::None},
		  {"MO4S", Field::AlternateTextures},
		  {"ICO2", Field::None},
		  {"MIC2", Field::None},
		  {"BODT", Field::None},
		  {"BOD2", Field::None},
		  {"DEST", Field::None},
		  {"DSTD", Field::Destruction},
		  {"DMDL", Field::None},
		  {"DMDT", Field::None},
		  {"DMDS", Field::AlternateTextures},
		  {"DSTF", Field::None},
		  {"YNAM", Field::FormId},
		  {"ZNAM", Field::FormId},
		  {"BMCT", Field::None},
		  {"ETYP", Field::FormId},
		  {"BIDS", Field::FormId},
		  {"BAMT", Field::FormId},
		  {"RNAM", Field::FormId},
		  {"KSIZ", Field::None},
		  {"KWDA", Field::FormIdArray},
		  {"DESC", Field::None},
		  {"MODL", Field::FormId},
		  {"DATA", Field::None},
		  {"DNAM", Field::None},
		  {"TNAM", Field::FormId}}},
		{"OTFT", {{"EDID", Field::None}, {"INAM", Field::FormIdArray}}},
		{"NPC_",
		 {{"EDID", Field::None},
		  {"VMAD", Field::Scripts},
		  {"OBND", Field::None},
		  {"ACBS", Field::None},
		  {"SNAM", Field::FormId},
		  {"INAM", Field::FormId},
		  {"VTCK", Field::FormId},
		  {"TPLT", Field::FormId},
		  {"RNAM", Field::FormId},
		  {"SPCT", Field::None},
		  {"SPLO", Field::FormId},
		  {"DEST", Field::None},
		  {"DSTD", Field::Destruction},
		  {"DMDL", Field::None},
		  {"DMDT", Field::None},
		  {"DMDS", Field::AlternateTextures},
		  {"DSTF", Field::None},
		  {"WNAM", Field::FormId},
		  {"ANAM", Field::FormId},
		  {"ATKR", Field::FormId},
		  {"ATKD", Field::Attack},
		  {"ATKE", Field::None},
		  {"SPOR", Field::FormId},
		  {"OCOR", Field::FormId},
		  {"GWOR", Field::FormId},
		  {"ECOR", Field::FormId},
		  {"PRKZ", Field::None},
		  {"PRKR", Field::FormId},
		  {"COCT", Field::None},
		  {"CNTO", Field::FormId},
		  {"COED", Field::ItemExtra},
		  {"AIDT", Field::None},
		  {"PKID", Field::FormId},
		  {"KSIZ", Field::None},
		  {"KWDA", Field::FormIdArray},
		  {"CNAM", Field::FormId},
		  {"FULL", Field::None},
		  {"SHRT", Field::None},
		  {"DATA", Field::None},
		  {"DNAM", Field::None},
		  {"PNAM", Field::FormId},
		  {"HCLF", Field::FormId},
		  {"ZNAM", Field::FormId},
		  {"GNAM", Field::FormId},
		  {"NAM5", Field::None},
		  {"NAM6", Field::None},
		  {"NAM7", Field::None},
		  {"NAM8", Field::None},
		  {"CSDT", Field::None},
		  {"CSDI", Field::FormId},
		  {"CSDC", Field::None},
		  {"CSCR", Field::FormId},
		  {"DOFT", Field::FormId},
		  {"SOFT", Field::FormId},
		  {"DPLT", Field::FormId},
		  {"CRIF", Field::FormId},
		  {"FTST", Field::FormId},
		  {"QNAM", Field::None},
		  {"NAM9", Field::None},
		  {"NAMA", Field::None},
		  {"TINI", Field::None},
		  {"TINC", Field::None},
		  {"TINV", Field::None},
		  {"TIAS", Field::None}}},
	};
	return layouts;
}

} // namespace

bool KnowsFormIds(const std::string& recordType) {
	return Layouts().count(recordType) != 0;
}

bool VisitFormIds(Record& record, const std::function<void(uint32_t& formId)>& visit, std::string& error) {
	auto layout = Layouts().find(record.type);
	if (layout == Layouts().end()) {
		error = "records of type " + record.type + " aren't supported";
		return false;
	}
	for (auto& sr : record.subrecords) {
		auto field = layout->second.find(sr.type);
		if (field == layout->second.end()) {
			error = record.type + " " + HexId(record.formId) + " has a subrecord " + sr.type + " the editor doesn't know";
			return false;
		}
		bool ok = true;
		switch (field->second) {
			case Field::None: break;
			case Field::FormId: ok = VisitAt(sr, 0, visit); break;
			case Field::FormIdArray:
				ok = sr.data.size() % 4 == 0;
				for (size_t offset = 0; ok && offset < sr.data.size(); offset += 4)
					ok = VisitAt(sr, offset, visit);
				break;
			case Field::AlternateTextures: ok = VisitAlternateTextures(sr, visit); break;
			case Field::Scripts: ok = VisitScripts(sr, visit); break;
			case Field::Destruction: ok = VisitAt(sr, 8, visit) && VisitAt(sr, 12, visit); break;
			case Field::Attack: ok = VisitAt(sr, 8, visit) && VisitAt(sr, 28, visit); break;
			case Field::ItemExtra:
				// Whether the second value is a FormID depends on the owner's record type.
				ok = VisitAt(sr, 0, visit) && sr.data.size() >= 8 && ReadLE<uint32_t>(sr.data.data() + 4) == 0;
				break;
		}
		if (!ok) {
			error = record.type + " " + HexId(record.formId) + " has a subrecord " + sr.type + " the editor can't read";
			return false;
		}
	}
	return true;
}

// ---------------------------------------------------------------------------
// PluginEditor
// ---------------------------------------------------------------------------

bool PluginEditor::Load(const std::string& path, std::string& error) {
	*this = PluginEditor();
	fileName = path.substr(path.find_last_of("/\\") + 1);

	std::ifstream file(std::filesystem::path(path), std::ios::binary);
	if (!file) {
		error = "can't open " + path;
		return false;
	}
	std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	if (bytes.size() < 24 || std::memcmp(bytes.data(), "TES4", 4) != 0) {
		error = fileName + " is no plugin";
		return false;
	}
	const uint32_t headerSize = ReadLE<uint32_t>(&bytes[4]);
	if (24 + static_cast<size_t>(headerSize) > bytes.size()) {
		error = fileName + ": truncated file header";
		return false;
	}
	header.type = "TES4";
	header.flags = ReadLE<uint32_t>(&bytes[8]);
	header.formId = ReadLE<uint32_t>(&bytes[12]);
	header.timestamp = ReadLE<uint16_t>(&bytes[16]);
	header.versionControl = ReadLE<uint16_t>(&bytes[18]);
	header.internalVersion = ReadLE<uint16_t>(&bytes[20]);
	headerUnknown = ReadLE<uint16_t>(&bytes[22]);
	std::string subError;
	if ((header.flags & kCompressedFlag) != 0 || !ParseSubrecords(&bytes[24], headerSize, header.subrecords, subError)) {
		error = fileName + ": can't read the file header " + subError;
		return false;
	}
	for (auto& sr : header.subrecords) {
		if (sr.type == "MAST")
			masters.emplace_back(reinterpret_cast<const char*>(sr.data.data()), std::find(sr.data.begin(), sr.data.end(), 0) - sr.data.begin());
		else if (sr.type == "HEDR" && sr.data.size() >= 12)
			nextObjectId = ReadLE<uint32_t>(sr.data.data() + 8);
	}

	// Walks a group's content: notes record types and the plugin's own object ids.
	std::function<bool(size_t, size_t)> scan = [&](size_t begin, size_t end) {
		size_t pos = begin;
		while (pos < end) {
			if (pos + 24 > end)
				return false;
			const uint32_t size = ReadLE<uint32_t>(&bytes[pos + 4]);
			if (std::memcmp(&bytes[pos], "GRUP", 4) == 0) {
				if (size < 24 || pos + size > end || !scan(pos + 24, pos + size))
					return false;
				pos += size;
				continue;
			}
			if (pos + 24 + static_cast<size_t>(size) > end)
				return false;
			recordTypes.emplace(reinterpret_cast<const char*>(&bytes[pos]), 4);
			const uint32_t formId = ReadLE<uint32_t>(&bytes[pos + 12]);
			if ((formId >> 24) >= masters.size())
				maxOwnObjectId = std::max(maxOwnObjectId, formId & 0x00FFFFFFu);
			pos += 24 + static_cast<size_t>(size);
		}
		return pos == end;
	};

	size_t pos = 24 + static_cast<size_t>(headerSize);
	while (pos < bytes.size()) {
		if (pos + 24 > bytes.size() || std::memcmp(&bytes[pos], "GRUP", 4) != 0) {
			error = fileName + ": unexpected data at offset " + std::to_string(pos);
			return false;
		}
		const uint32_t size = ReadLE<uint32_t>(&bytes[pos + 4]);
		if (size < 24 || pos + size > bytes.size() || ReadLE<uint32_t>(&bytes[pos + 12]) != 0 || !scan(pos + 24, pos + size)) {
			error = fileName + ": broken group at offset " + std::to_string(pos);
			return false;
		}
		Group group;
		group.label.assign(reinterpret_cast<const char*>(&bytes[pos + 8]), 4);
		std::memcpy(group.header, &bytes[pos], 24);
		group.raw.assign(bytes.begin() + pos, bytes.begin() + pos + size);
		groups.push_back(std::move(group));
		pos += size;
	}
	return true;
}

void PluginEditor::Create(const std::string& name, bool light) {
	*this = PluginEditor();
	fileName = name;
	created = true;
	header.type = "TES4";
	header.flags = light ? kLightFlag : 0;
	header.internalVersion = kFormVersion;
	Subrecord hedr;
	hedr.type = "HEDR";
	hedr.data.resize(12, 0);
	const float version = 1.7f;
	std::memcpy(hedr.data.data(), &version, 4);
	header.subrecords.push_back(hedr);
	Subrecord cnam;
	cnam.type = "CNAM";
	const std::string author = "BodySlide";
	cnam.data.assign(author.begin(), author.end());
	cnam.data.push_back(0);
	header.subrecords.push_back(cnam);
}

bool PluginEditor::IsLight() const {
	return (header.flags & kLightFlag) != 0 || Lower(std::filesystem::path(fileName).extension().string()) == ".esl";
}

int PluginEditor::FileIndex(const std::string& plugin) const {
	const std::string lower = Lower(plugin);
	for (size_t i = 0; i < masters.size(); ++i) {
		if (Lower(masters[i]) == lower)
			return static_cast<int>(i);
	}
	return lower == Lower(fileName) ? static_cast<int>(masters.size()) : -1;
}

const std::string& PluginEditor::PluginOfFileIndex(uint32_t fileIndex) const {
	return fileIndex < masters.size() ? masters[fileIndex] : fileName;
}

PluginEditor::Group* PluginEditor::FindGroup(const std::string& label) {
	for (auto& group : groups) {
		if (group.label == label)
			return &group;
	}
	return nullptr;
}

PluginEditor::Group* PluginEditor::AddGroup(const std::string& label) {
	Group group;
	group.label = label;
	group.opened = true;
	group.added = true;
	std::memcpy(group.header, "GRUP", 4);
	std::memcpy(group.header + 8, label.data(), 4);
	const size_t rank = GroupRank(label);
	auto it = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return GroupRank(g.label) > rank; });
	return &*groups.insert(it, std::move(group));
}

bool PluginEditor::OpenGroup(Group& group, std::string& error) {
	if (group.opened)
		return true;
	size_t pos = 24;
	while (pos < group.raw.size()) {
		if (pos + 24 > group.raw.size() || std::memcmp(&group.raw[pos], "GRUP", 4) == 0) {
			error = fileName + ": the group " + group.label + " holds other groups";
			return false;
		}
		const uint32_t size = ReadLE<uint32_t>(&group.raw[pos + 4]);
		if (pos + 24 + static_cast<size_t>(size) > group.raw.size()) {
			error = fileName + ": broken record in the group " + group.label;
			return false;
		}
		Entry entry;
		std::memcpy(entry.header, &group.raw[pos], 24);
		entry.data.assign(group.raw.begin() + pos + 24, group.raw.begin() + pos + 24 + size);
		group.entries.push_back(std::move(entry));
		pos += 24 + static_cast<size_t>(size);
	}
	group.raw.clear();
	group.raw.shrink_to_fit();
	group.opened = true;
	return true;
}

bool PluginEditor::ReadEntry(const Entry& entry, Record& out, std::string& error) const {
	out = Record();
	out.type.assign(reinterpret_cast<const char*>(entry.header), 4);
	out.flags = ReadLE<uint32_t>(entry.header + 8);
	out.formId = ReadLE<uint32_t>(entry.header + 12);
	out.timestamp = ReadLE<uint16_t>(entry.header + 16);
	out.versionControl = ReadLE<uint16_t>(entry.header + 18);
	out.internalVersion = ReadLE<uint16_t>(entry.header + 20);
	const std::vector<uint8_t>* data = &entry.data;
	std::vector<uint8_t> decompressed;
	if ((out.flags & kCompressedFlag) != 0) {
		if (entry.data.size() < 4) {
			error = fileName + ": broken compressed record " + out.type + " " + HexId(out.formId);
			return false;
		}
		uLongf length = ReadLE<uint32_t>(entry.data.data());
		decompressed.resize(length);
		if (uncompress(decompressed.data(), &length, entry.data.data() + 4, static_cast<uLong>(entry.data.size() - 4)) != Z_OK || length != decompressed.size()) {
			error = fileName + ": can't decompress " + out.type + " " + HexId(out.formId);
			return false;
		}
		data = &decompressed;
		out.flags &= ~kCompressedFlag;
	}
	out.dataSize = static_cast<uint32_t>(data->size());
	std::string subError;
	if (!ParseSubrecords(data->data(), data->size(), out.subrecords, subError)) {
		error = fileName + ": " + out.type + " " + HexId(out.formId) + ": " + subError;
		return false;
	}
	return true;
}

bool PluginEditor::AddMasters(const std::vector<std::string>& names, std::string& error) {
	std::vector<std::string> added;
	for (auto& name : names) {
		if (FileIndex(name) >= 0)
			continue;
		if (std::none_of(added.begin(), added.end(), [&](const std::string& a) { return Lower(a) == Lower(name); }))
			added.push_back(name);
	}
	if (added.empty())
		return true;
	if (masters.size() + added.size() > 0xFE) {
		error = fileName + " can't have more than 254 masters";
		return false;
	}

	if (!groups.empty()) {
		std::string unknown;
		for (auto& type : recordTypes) {
			if (!KnowsFormIds(type))
				unknown += (unknown.empty() ? "" : ", ") + type;
		}
		if (!unknown.empty()) {
			error = fileName + " has records of types whose FormIDs the editor doesn't know (" + unknown + "), so its own FormIDs can't be renumbered for new masters";
			return false;
		}
		// The plugin's own FormIDs move from the old file index (or one above it) to the new one.
		const uint32_t oldSelf = static_cast<uint32_t>(masters.size());
		const uint32_t newSelf = static_cast<uint32_t>(masters.size() + added.size());
		auto renumber = [&](uint32_t& formId) {
			if ((formId >> 24) >= oldSelf)
				formId = (newSelf << 24) | (formId & 0x00FFFFFFu);
		};
		// Renumber a copy, so the plugin stays unchanged on an error.
		std::vector<Group> renumbered = groups;
		for (auto& group : renumbered) {
			if (!OpenGroup(group, error))
				return false;
			for (auto& entry : group.entries) {
				Record record;
				if (entry.changed)
					record = entry.record;
				else if (!ReadEntry(entry, record, error))
					return false;
				renumber(record.formId);
				if (!VisitFormIds(record, renumber, error)) {
					error = fileName + ": " + error;
					return false;
				}
				entry.record = std::move(record);
				entry.changed = true;
			}
		}
		groups = std::move(renumbered);
	}
	masters.insert(masters.end(), added.begin(), added.end());
	return true;
}

bool PluginEditor::GetRecord(const std::string& type, uint32_t formId, Record& out, std::string& error) {
	Group* group = FindGroup(type);
	if (!group || !OpenGroup(*group, error))
		return false;
	for (auto& entry : group->entries) {
		if (ReadLE<uint32_t>(entry.header + 12) != formId)
			continue;
		if (entry.changed) {
			out = entry.record;
			return true;
		}
		return ReadEntry(entry, out, error);
	}
	return false;
}

bool PluginEditor::SetRecord(const Record& record, std::string& error) {
	if (record.type.size() != 4) {
		error = "bad record type '" + record.type + "'";
		return false;
	}
	Group* group = FindGroup(record.type);
	if (!group)
		group = AddGroup(record.type);
	if (!OpenGroup(*group, error))
		return false;
	Entry* entry = nullptr;
	for (auto& e : group->entries) {
		if (ReadLE<uint32_t>(e.header + 12) == record.formId)
			entry = &e;
	}
	if (!entry) {
		group->entries.emplace_back();
		entry = &group->entries.back();
		std::memcpy(entry->header, record.type.data(), 4);
		++addedRecords;
	}
	std::memcpy(entry->header + 12, &record.formId, 4);
	entry->changed = true;
	entry->record = record;
	entry->record.flags &= ~kCompressedFlag;
	entry->data.clear();
	recordTypes.insert(record.type);
	if ((record.formId >> 24) >= masters.size())
		maxOwnObjectId = std::max(maxOwnObjectId, record.formId & 0x00FFFFFFu);
	return true;
}

uint32_t PluginEditor::NewFormId(std::string& error) {
	const uint32_t id = std::max({nextObjectId, maxOwnObjectId + 1, 0x800u});
	if (IsLight() && id > 0xFFF) {
		error = fileName + " is a light plugin without a free FormID (0x800-0xFFF) left";
		return 0;
	}
	if (id > 0x00FFFFFFu) {
		error = fileName + " has no free FormID left";
		return 0;
	}
	maxOwnObjectId = id;
	nextObjectId = id + 1;
	return (static_cast<uint32_t>(masters.size()) << 24) | id;
}

bool PluginEditor::Save(const std::string& path, std::string& error) {
	int addedGroups = 0;
	int recordCount = 0;
	for (auto& group : groups) {
		addedGroups += group.added ? 1 : 0;
		recordCount += 1 + static_cast<int>(group.entries.size());
	}

	// File header: masters after HEDR, CNAM and SNAM, before the rest.
	Record tes4 = header;
	tes4.subrecords.clear();
	std::vector<Subrecord> rest;
	bool beforeMasters = true;
	for (auto& sr : header.subrecords) {
		if (sr.type == "MAST" || sr.type == "DATA") {
			beforeMasters = false;
			continue;
		}
		if (sr.type != "HEDR" && sr.type != "CNAM" && sr.type != "SNAM")
			beforeMasters = false;
		(beforeMasters ? tes4.subrecords : rest).push_back(sr);
	}
	for (auto& master : masters) {
		Subrecord mast;
		mast.type = "MAST";
		mast.data.assign(master.begin(), master.end());
		mast.data.push_back(0);
		tes4.subrecords.push_back(std::move(mast));
		Subrecord data;
		data.type = "DATA";
		data.data.resize(8, 0);
		tes4.subrecords.push_back(std::move(data));
	}
	tes4.subrecords.insert(tes4.subrecords.end(), rest.begin(), rest.end());
	for (auto& sr : tes4.subrecords) {
		if (sr.type != "HEDR" || sr.data.size() < 12)
			continue;
		// Number of records (groups counted too) and the next free object id.
		const int32_t count = created ? recordCount : ReadLE<int32_t>(sr.data.data() + 4) + addedRecords + addedGroups;
		std::memcpy(sr.data.data() + 4, &count, 4);
		const uint32_t next = std::max(nextObjectId, maxOwnObjectId + 1);
		std::memcpy(sr.data.data() + 8, &next, 4);
	}

	std::vector<uint8_t> out;
	WriteRecord(out, tes4, headerUnknown);
	for (auto& group : groups) {
		if (!group.opened) {
			out.insert(out.end(), group.raw.begin(), group.raw.end());
			continue;
		}
		if (group.entries.empty())
			continue;
		const size_t start = out.size();
		out.insert(out.end(), group.header, group.header + 24);
		for (auto& entry : group.entries) {
			if (!entry.changed) {
				out.insert(out.end(), entry.header, entry.header + 24);
				out.insert(out.end(), entry.data.begin(), entry.data.end());
			}
			else
				WriteRecord(out, entry.record, ReadLE<uint16_t>(entry.header + 22));
		}
		PatchLE<uint32_t>(out, start + 4, static_cast<uint32_t>(out.size() - start));
	}

	const std::filesystem::path target(path);
	std::filesystem::path temp = target;
	temp += ".tmp";
	{
		std::ofstream file(temp, std::ios::binary | std::ios::trunc);
		if (!file || !file.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size())) || !file.flush()) {
			error = "can't write " + temp.string();
			std::error_code ignored;
			std::filesystem::remove(temp, ignored);
			return false;
		}
	}
	std::error_code ec;
	// A file with more than one hard link (deployed by a mod manager) is overwritten in place, so all its links see the change.
	if (std::filesystem::exists(target, ec) && std::filesystem::hard_link_count(target, ec) > 1) {
		std::ofstream file(target, std::ios::binary | std::ios::trunc);
		const bool written = file && file.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size())) && file.flush();
		std::filesystem::remove(temp, ec);
		if (!written) {
			error = "can't overwrite " + path;
			return false;
		}
		return true;
	}
	std::filesystem::rename(temp, target, ec);
	if (ec) {
		error = "can't replace " + path + ": " + ec.message();
		std::filesystem::remove(temp, ec);
		return false;
	}
	return true;
}

} // namespace esp
