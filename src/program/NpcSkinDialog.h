/*
 * NpcSkinDialog — changes the body and head textures of an NPC and saves
 * them into the output mod (docs/leveled-list-viewer.md → Editing plugins).
 */

#pragma once

#include "../components/LeveledListData.h"

#include <array>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <wx/wx.h>

/// Asks for the output mod (folder, plugin, ESL flag) and stores it in the
/// config (LLPreviewer/OutputModFolder, OutputPlugin, OutputLight). True if
/// it was changed. `dataPath` is the Data folder, which the output mod
/// mustn't be in.
bool EditOutputMod(wxWindow* parent, const std::string& dataPath);

class NpcSkinDialog : public wxDialog {
public:
	using Textures = lldata::LeveledListData::BodyPartTextures;
	/// Head textures to replace: texture path as a TXST stores it, in lower case → new path.
	using HeadTextures = std::map<std::string, std::string>;

	/// `current`: the NPC's texture sets (TX00-TX07) per body part.
	/// `modelSpaceNormals`: per body part, the shown skin has a model space normal map.
	/// `headTextures`: the textures of the head's skin in the FaceGen NIF.
	/// `preview` shows texture sets and head textures on the actor; nulls show the NPC's own again.
	NpcSkinDialog(wxWindow* parent,
				  lldata::LeveledListData& data,
				  const lldata::NPCEntry& npc,
				  const lldata::NpcSkinEditInfo& info,
				  const Textures& current,
				  const std::array<bool, 3>& modelSpaceNormals,
				  const std::vector<std::string>& headTextures,
				  const std::string& dataPath,
				  const std::string& backupDir,
				  std::function<void(const Textures*, const HeadTextures*)> preview);

	/// What was saved ("plugin", "FaceGen NIF"); empty if nothing was saved.
	const std::string& Saved() const { return saved_; }

private:
	void OnBrowse(int part, int field);
	// Takes the textures with the names of the shown ones from a folder.
	void OnChooseFolder(wxCommandEvent& event);
	void OnPreview(wxCommandEvent& event);
	void OnSave(wxCommandEvent& event);
	void OnCancel(wxCommandEvent& event);
	void OnClose(wxCloseEvent& event);
	/// The texture sets the fields show; `changed` per body part.
	Textures FieldTextures(std::array<bool, 3>& changed) const;
	void ShowHeadTextures();
	void EndPreview();

	lldata::LeveledListData& data_;
	lldata::NpcKey npc_;
	lldata::NpcSkinEditInfo info_;
	Textures current_;
	Textures hidden_; // the TXST slots without a field, as a chosen folder has them
	std::vector<std::string> headTextures_;
	HeadTextures headReplacements_;
	std::array<bool, 3> modelSpaceNormals_;
	std::string dataPath_;
	std::string backupDir_;
	std::function<void(const Textures*, const HeadTextures*)> preview_;
	bool previewing_ = false;
	std::string saved_;

	std::array<std::array<wxTextCtrl*, 4>, 3> fields_{};
	wxTextCtrl* folderText_ = nullptr;
	wxStaticText* folderResult_ = nullptr;
	wxStaticText* headText_ = nullptr;
};
