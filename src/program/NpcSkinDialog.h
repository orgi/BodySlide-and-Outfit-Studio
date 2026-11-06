/*
 * NpcSkinDialog — changes the body textures of an NPC and saves them with the
 * NPC's override into a plugin (docs/leveled-list-viewer.md → Editing plugins).
 */

#pragma once

#include "../components/LeveledListData.h"

#include <array>
#include <functional>
#include <string>
#include <vector>

#include <wx/wx.h>

class NpcSkinDialog : public wxDialog {
public:
	using Textures = lldata::LeveledListData::BodyPartTextures;

	/// `current`: the NPC's texture sets (TX00-TX07) per body part.
	/// `modelSpaceNormals`: per body part, the shown skin has a model space normal map.
	/// `preview` shows texture sets on the actor; null shows the NPC's own again.
	NpcSkinDialog(wxWindow* parent,
				  lldata::LeveledListData& data,
				  const lldata::NPCEntry& npc,
				  const lldata::NpcSkinEditInfo& info,
				  const Textures& current,
				  const std::array<bool, 3>& modelSpaceNormals,
				  const std::string& dataPath,
				  const std::string& backupDir,
				  std::function<void(const Textures*)> preview);

	/// The plugin the override was saved into; empty if nothing was saved.
	const std::string& SavedPlugin() const { return savedPlugin_; }

private:
	struct Target {
		std::string name;
		std::string path;
		bool create = false;
	};

	void OnBrowse(int part, int field);
	void OnPreview(wxCommandEvent& event);
	void OnNewPlugin(wxCommandEvent& event);
	void OnTargetChanged(wxCommandEvent& event);
	void OnSave(wxCommandEvent& event);
	void OnCancel(wxCommandEvent& event);
	void OnClose(wxCloseEvent& event);
	/// The texture sets the fields show; `changed` per body part.
	Textures FieldTextures(std::array<bool, 3>& changed) const;
	void EndPreview();

	lldata::LeveledListData& data_;
	lldata::NpcKey npc_;
	lldata::NpcSkinEditInfo info_;
	Textures current_;
	std::array<bool, 3> modelSpaceNormals_;
	std::string dataPath_;
	std::string backupDir_;
	std::function<void(const Textures*)> preview_;
	bool previewing_ = false;
	std::string savedPlugin_;

	std::array<std::array<wxTextCtrl*, 4>, 3> fields_{};
	std::vector<Target> targets_;
	wxChoice* targetChoice_ = nullptr;
	wxCheckBox* lightCheck_ = nullptr;
	wxCheckBox* activateCheck_ = nullptr;
};
