/*
 * Skyrim SE/AE plugin editor.
 *
 * Changes and adds records of a plugin and writes it back. Groups and records
 * that aren't changed are written back byte for byte as they were read.
 */

#pragma once

#include "ESPReader.h"

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace esp {

/// True if VisitFormIds() knows the layout of records of this type (TXST, ARMA, ARMO, OTFT, NPC_).
bool KnowsFormIds(const std::string& recordType);

/// Calls `visit` for each non-null FormID a record of a type KnowsFormIds()
/// knows stores in its subrecords (not the record's own FormID); `visit` may
/// change it. False with `error` set if the record has a subrecord or data
/// whose layout the editor doesn't know; then `record` may be partly visited.
bool VisitFormIds(Record& record, const std::function<void(uint32_t& formId)>& visit, std::string& error);

/// A plugin file opened for editing.
class PluginEditor {
public:
	/// Reads a plugin. False with `error` set if it can't be read.
	bool Load(const std::string& path, std::string& error);
	/// Starts a new plugin without masters and records.
	void Create(const std::string& fileName, bool light);

	const std::string& FileName() const { return fileName; }
	const std::vector<std::string>& Masters() const { return masters; }
	uint32_t Flags() const { return header.flags; }
	bool IsLocalized() const { return (header.flags & 0x80) != 0; }
	/// Light plugin: ESL flag or .esl extension.
	bool IsLight() const;

	/// The file index records of `plugin` (a master or this plugin) have in this plugin; -1 if none.
	int FileIndex(const std::string& plugin) const;
	/// The plugin a file index of this plugin names: a master, or this plugin for an index above the masters.
	const std::string& PluginOfFileIndex(uint32_t fileIndex) const;

	/// The record types of the plugin, those inside other groups included.
	const std::set<std::string>& RecordTypes() const { return recordTypes; }

	/// Appends masters (those it already has are skipped). The plugin's own
	/// FormIDs move to the new file index; this needs every record to be of a
	/// type KnowsFormIds() knows. False with `error` set and the plugin
	/// unchanged otherwise.
	bool AddMasters(const std::vector<std::string>& names, std::string& error);

	/// The record of this type with this FormID (as the plugin stores it),
	/// decompressed. False if there is none; `error` is set if it can't be read.
	bool GetRecord(const std::string& type, uint32_t formId, Record& out, std::string& error);
	/// Replaces the record of its type and FormID, or adds it. Records are written uncompressed.
	bool SetRecord(const Record& record, std::string& error);

	/// A new FormID of the plugin's own. 0 with `error` set if a light plugin has no free id left.
	uint32_t NewFormId(std::string& error);

	/// Writes the plugin to `path`, through a temporary file next to it; a
	/// file with more than one hard link is overwritten in place.
	bool Save(const std::string& path, std::string& error);

private:
	struct Entry {
		uint8_t header[24]{};
		std::vector<uint8_t> data; // as stored, compressed if the record's flag says so
		bool changed = false;
		Record record; // the record to write when changed
	};
	struct Group {
		std::string label;
		uint8_t header[24]{};
		std::vector<uint8_t> raw; // the whole group as read, while it isn't opened
		bool opened = false;
		std::vector<Entry> entries;
		bool added = false;
	};

	Group* FindGroup(const std::string& label);
	Group* AddGroup(const std::string& label);
	bool OpenGroup(Group& group, std::string& error);
	bool ReadEntry(const Entry& entry, Record& out, std::string& error) const;

	std::string fileName;
	Record header; // TES4
	uint16_t headerUnknown = 0;
	std::vector<std::string> masters;
	std::vector<Group> groups;
	std::set<std::string> recordTypes;
	uint32_t maxOwnObjectId = 0;
	uint32_t nextObjectId = 0x800;
	int addedRecords = 0;
	bool created = false;
};

} // namespace esp
