/*
 * NpcSkinDialog — changes the body textures of an NPC and saves them with the
 * NPC's override into a plugin.
 */

#include "NpcSkinDialog.h"
#include "../utils/ConfigurationManager.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

#include <wx/statline.h>
#include <wx/textdlg.h>

extern ConfigurationManager Config;

namespace {

const char* const kPartLabels[3] = {"Body", "Hands", "Feet"};
// The TXST slots the dialog shows: diffuse, normal, subsurface tint, specular.
const int kFieldSlots[4] = {0, 1, 3, 7};
const char* const kFieldLabels[4] = {"Diffuse", "Normal", "Subsurface", "Specular"};
const char* const kFieldTips[4] = {"TX00: the color map", "TX01: the normal map (model space normal maps end in _msn)", "TX03: the subsurface tint map (_sk)", "TX07: the specular map (_s)"};

std::array<std::string, 8>& Part(NpcSkinDialog::Textures& textures, int part) {
	return part == 0 ? textures.body : part == 1 ? textures.hands : textures.feet;
}

const std::array<std::string, 8>& Part(const NpcSkinDialog::Textures& textures, int part) {
	return part == 0 ? textures.body : part == 1 ? textures.hands : textures.feet;
}

std::string LowerCase(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

// A texture path as a TXST stores it: relative to the textures folder, with backslashes.
std::string TxstPath(std::string path) {
	while (!path.empty() && std::isspace(static_cast<unsigned char>(path.back())))
		path.pop_back();
	while (!path.empty() && std::isspace(static_cast<unsigned char>(path.front())))
		path.erase(path.begin());
	std::replace(path.begin(), path.end(), '/', '\\');
	while (!path.empty() && path.front() == '\\')
		path.erase(path.begin());
	if (LowerCase(path).rfind("data\\", 0) == 0)
		path.erase(0, 5);
	if (LowerCase(path).rfind("textures\\", 0) == 0)
		path.erase(0, 9);
	return path;
}

// The path below `folder` of a file, as a TXST stores it; empty if the file isn't in it.
std::string PathBelow(const std::string& file, const std::string& folder) {
	std::string f = file;
	std::string d = folder;
	std::replace(f.begin(), f.end(), '\\', '/');
	std::replace(d.begin(), d.end(), '\\', '/');
	if (!d.empty() && d.back() != '/')
		d += '/';
	if (f.size() > d.size() && LowerCase(f.substr(0, d.size())) == LowerCase(d))
		return TxstPath(f.substr(d.size()));
	// The file dialog can return the folder's target when it is reached through a link.
	std::error_code ec;
	const auto canonicalFile = std::filesystem::weakly_canonical(std::filesystem::path(file), ec);
	const auto canonicalFolder = std::filesystem::weakly_canonical(std::filesystem::path(folder), ec);
	if (ec)
		return {};
	const auto relative = canonicalFile.lexically_relative(canonicalFolder);
	if (relative.empty() || relative.string().rfind("..", 0) == 0)
		return {};
	return TxstPath(relative.string());
}

} // namespace

NpcSkinDialog::NpcSkinDialog(wxWindow* parent,
							 lldata::LeveledListData& data,
							 const lldata::NPCEntry& npc,
							 const lldata::NpcSkinEditInfo& info,
							 const Textures& current,
							 const std::array<bool, 3>& modelSpaceNormals,
							 const std::string& dataPath,
							 const std::string& backupDir,
							 std::function<void(const Textures*)> preview)
	: wxDialog(parent, wxID_ANY, _("NPC Body Textures"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
	, data_(data)
	, npc_(npc.Key())
	, info_(info)
	, current_(current)
	, modelSpaceNormals_(modelSpaceNormals)
	, dataPath_(dataPath)
	, backupDir_(backupDir)
	, preview_(std::move(preview)) {
	wxBoxSizer* top = new wxBoxSizer(wxVERTICAL);

	wxString about = wxString::Format(_("NPC: %s\nWinning record: %s\nSkin: %s"),
									  wxString::FromUTF8(npc.displayName),
									  wxString::FromUTF8(info.winnerPlugin),
									  wxString::FromUTF8(info.skinText));
	if (!info.female)
		about += _("\nA male NPC: the textures are stored as its skin's male textures.");
	top->Add(new wxStaticText(this, wxID_ANY, about), 0, wxALL, 8);

	for (int part = 0; part < 3; ++part) {
		wxStaticBoxSizer* box = new wxStaticBoxSizer(wxVERTICAL, this, wxGetTranslation(kPartLabels[part]));
		wxFlexGridSizer* grid = new wxFlexGridSizer(3, 4, 6);
		grid->AddGrowableCol(1, 1);
		for (int field = 0; field < 4; ++field) {
			wxStaticText* label = new wxStaticText(box->GetStaticBox(), wxID_ANY, wxGetTranslation(kFieldLabels[field]));
			label->SetToolTip(wxGetTranslation(kFieldTips[field]));
			grid->Add(label, 0, wxALIGN_CENTER_VERTICAL);
			wxTextCtrl* text = new wxTextCtrl(box->GetStaticBox(), wxID_ANY, wxString::FromUTF8(Part(current_, part)[kFieldSlots[field]]), wxDefaultPosition, wxSize(420, -1));
			text->SetToolTip(_("Path below the textures folder of the Data folder, loose or in an archive"));
			grid->Add(text, 1, wxEXPAND);
			wxButton* browse = new wxButton(box->GetStaticBox(), wxID_ANY, "...", wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
			browse->SetToolTip(_("Choose a loose texture of the Data folder"));
			browse->Bind(wxEVT_BUTTON, [this, part, field](wxCommandEvent&) { OnBrowse(part, field); });
			grid->Add(browse, 0);
			fields_[part][field] = text;
			if (!info.hasPart[part]) {
				text->Disable();
				browse->Disable();
			}
		}
		if (!info.hasPart[part])
			box->Add(new wxStaticText(box->GetStaticBox(), wxID_ANY, _("The skin has no armor addon for this part of the NPC's race.")), 0, wxBOTTOM, 4);
		box->Add(grid, 0, wxEXPAND | wxALL, 4);
		top->Add(box, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
	}

	// The plugin the override goes into
	wxBoxSizer* targetSizer = new wxBoxSizer(wxHORIZONTAL);
	targetSizer->Add(new wxStaticText(this, wxID_ANY, _("Store in:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
	targetChoice_ = new wxChoice(this, wxID_ANY);
	targetChoice_->SetToolTip(_("Plugins of the load order that hold the NPC's winning record or load after it"));
	const std::string lastTarget = Config["LLPreviewer/BodyTexturesPlugin"];
	int selection = wxNOT_FOUND;
	for (auto& target : info.targets) {
		wxString label = wxString::FromUTF8(target.name);
		if (target.holdsNpc)
			label += _(" (holds the NPC's record)");
		else if (!target.missingMasters.empty())
			label += wxString::Format(_(" (gets %zu masters)"), target.missingMasters.size());
		targetChoice_->Append(label);
		if (LowerCase(target.name) == LowerCase(lastTarget))
			selection = static_cast<int>(targets_.size());
		targets_.push_back({target.name, target.path, false});
	}
	if (selection != wxNOT_FOUND)
		targetChoice_->SetSelection(selection);
	targetChoice_->Bind(wxEVT_CHOICE, &NpcSkinDialog::OnTargetChanged, this);
	targetSizer->Add(targetChoice_, 1, wxALIGN_CENTER_VERTICAL);
	wxButton* newPlugin = new wxButton(this, wxID_ANY, _("New plugin..."));
	newPlugin->Bind(wxEVT_BUTTON, &NpcSkinDialog::OnNewPlugin, this);
	targetSizer->Add(newPlugin, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 5);
	top->Add(targetSizer, 0, wxEXPAND | wxLEFT | wxRIGHT, 8);

	if (!info.excluded.empty()) {
		wxStaticText* excluded = new wxStaticText(this, wxID_ANY, wxString::Format(_("%zu plugins after %s can't take the override (hover for the reasons)."), info.excluded.size(), wxString::FromUTF8(info.winnerPlugin)));
		wxString reasons;
		for (size_t i = 0; i < info.excluded.size() && i < 40; ++i)
			reasons += wxString::FromUTF8(info.excluded[i]) + "\n";
		if (info.excluded.size() > 40)
			reasons += wxString::Format(_("... and %zu more (see the log)"), info.excluded.size() - 40);
		excluded->SetToolTip(reasons);
		top->Add(excluded, 0, wxLEFT | wxRIGHT | wxTOP, 8);
		for (auto& reason : info.excluded)
			wxLogMessage("Body textures: excluded %s", reason);
	}

	wxBoxSizer* newSizer = new wxBoxSizer(wxHORIZONTAL);
	lightCheck_ = new wxCheckBox(this, wxID_ANY, _("Light plugin (ESL flag)"));
	lightCheck_->SetValue(true);
	lightCheck_->SetToolTip(_("A new plugin is flagged as light, so it doesn't take a load order slot"));
	activateCheck_ = new wxCheckBox(this, wxID_ANY, _("Activate in Plugins.txt"));
	activateCheck_->SetValue(true);
	activateCheck_->SetToolTip(_("Append the new plugin to Plugins.txt as active (Plugins.txt is backed up first)"));
	newSizer->Add(lightCheck_, 0, wxRIGHT, 10);
	newSizer->Add(activateCheck_, 0);
	top->Add(newSizer, 0, wxALL, 8);
	lightCheck_->Disable();
	activateCheck_->Disable();

	top->Add(new wxStaticLine(this), 0, wxEXPAND | wxLEFT | wxRIGHT, 8);
	wxBoxSizer* buttons = new wxBoxSizer(wxHORIZONTAL);
	wxButton* previewButton = new wxButton(this, wxID_ANY, _("Preview"));
	previewButton->SetToolTip(_("Show the textures on the actor without saving them"));
	previewButton->Bind(wxEVT_BUTTON, &NpcSkinDialog::OnPreview, this);
	buttons->Add(previewButton, 0);
	buttons->AddStretchSpacer();
	wxButton* save = new wxButton(this, wxID_OK, _("Save"));
	save->Bind(wxEVT_BUTTON, &NpcSkinDialog::OnSave, this);
	buttons->Add(save, 0, wxRIGHT, 5);
	wxButton* cancel = new wxButton(this, wxID_CANCEL, _("Cancel"));
	cancel->Bind(wxEVT_BUTTON, &NpcSkinDialog::OnCancel, this);
	buttons->Add(cancel, 0);
	top->Add(buttons, 0, wxEXPAND | wxALL, 8);
	Bind(wxEVT_CLOSE_WINDOW, &NpcSkinDialog::OnClose, this);

	SetSizerAndFit(top);
	CenterOnParent();
}

NpcSkinDialog::Textures NpcSkinDialog::FieldTextures(std::array<bool, 3>& changed) const {
	Textures textures = current_;
	for (int part = 0; part < 3; ++part) {
		changed[part] = false;
		if (!info_.hasPart[part])
			continue;
		for (int field = 0; field < 4; ++field) {
			const int slot = kFieldSlots[field];
			std::string value = TxstPath(fields_[part][field]->GetValue().ToStdString(wxConvUTF8));
			if (LowerCase(value) != LowerCase(TxstPath(Part(current_, part)[slot])))
				changed[part] = true;
			Part(textures, part)[slot] = value;
		}
	}
	return textures;
}

void NpcSkinDialog::OnBrowse(int part, int field) {
	std::string textures = lldata::LeveledListData::ResolveCaseInsensitive(dataPath_, "textures");
	if (textures.empty())
		textures = dataPath_ + "textures";
	std::string startDir = textures;
	std::string value = TxstPath(fields_[part][field]->GetValue().ToStdString(wxConvUTF8));
	auto slash = value.find_last_of('\\');
	if (slash != std::string::npos) {
		std::string folder = value.substr(0, slash);
		std::replace(folder.begin(), folder.end(), '\\', '/');
		std::string resolved = lldata::LeveledListData::ResolveCaseInsensitive(dataPath_, "textures/" + folder);
		if (!resolved.empty())
			startDir = resolved;
	}
	wxFileDialog dialog(this, _("Choose a texture"), wxString::FromUTF8(startDir), "", _("DirectDraw Surface (*.dds)|*.dds;*.DDS"), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
	if (dialog.ShowModal() != wxID_OK)
		return;
	std::string chosen = PathBelow(dialog.GetPath().ToStdString(wxConvUTF8), textures);
	if (chosen.empty()) {
		wxLogError("Body textures: %s is not in the textures folder of the Data folder", dialog.GetPath());
		wxMessageBox(_("The texture must be in the textures folder of the Data folder."), _("Body Textures"), wxICON_ERROR, this);
		return;
	}
	fields_[part][field]->SetValue(wxString::FromUTF8(chosen));
}

void NpcSkinDialog::OnPreview(wxCommandEvent& WXUNUSED(event)) {
	std::array<bool, 3> changed{};
	Textures textures = FieldTextures(changed);
	previewing_ = true;
	if (preview_)
		preview_(&textures);
}

void NpcSkinDialog::EndPreview() {
	if (previewing_ && preview_)
		preview_(nullptr);
	previewing_ = false;
}

void NpcSkinDialog::OnNewPlugin(wxCommandEvent& WXUNUSED(event)) {
	// Without an extension the name gets .esp.
	wxTextEntryDialog dialog(this, _("File name of the new plugin in the Data folder:"), _("New Plugin"), "BodyTextures");
	if (dialog.ShowModal() != wxID_OK)
		return;
	std::string name = dialog.GetValue().ToStdString(wxConvUTF8);
	while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back())))
		name.pop_back();
	const std::string extension = LowerCase(std::filesystem::path(name).extension().string());
	if (extension.empty())
		name += ".esp";
	if (name.empty() || name.find_first_of("/\\:*?\"<>|") != std::string::npos || (!extension.empty() && extension != ".esp" && extension != ".esl")) {
		wxMessageBox(_("Enter a file name ending in .esp or .esl, without a folder."), _("New Plugin"), wxICON_ERROR, this);
		return;
	}
	if (!lldata::LeveledListData::ResolveCaseInsensitive(dataPath_, name).empty()) {
		wxMessageBox(wxString::Format(_("%s exists already."), wxString::FromUTF8(name)), _("New Plugin"), wxICON_ERROR, this);
		return;
	}
	auto created = std::find_if(targets_.begin(), targets_.end(), [](const Target& t) { return t.create; });
	if (created != targets_.end()) {
		const int index = static_cast<int>(created - targets_.begin());
		*created = {name, dataPath_ + name, true};
		targetChoice_->SetString(index, wxString::Format(_("%s (new)"), wxString::FromUTF8(name)));
		targetChoice_->SetSelection(index);
	}
	else {
		targets_.push_back({name, dataPath_ + name, true});
		targetChoice_->SetSelection(targetChoice_->Append(wxString::Format(_("%s (new)"), wxString::FromUTF8(name))));
	}
	wxCommandEvent changed;
	OnTargetChanged(changed);
}

void NpcSkinDialog::OnTargetChanged(wxCommandEvent& WXUNUSED(event)) {
	const int selection = targetChoice_->GetSelection();
	const bool create = selection != wxNOT_FOUND && targets_[selection].create;
	lightCheck_->Enable(create);
	activateCheck_->Enable(create);
}

void NpcSkinDialog::OnSave(wxCommandEvent& WXUNUSED(event)) {
	const int selection = targetChoice_->GetSelection();
	if (selection == wxNOT_FOUND) {
		wxMessageBox(_("Choose the plugin the override is stored in."), _("Body Textures"), wxICON_INFORMATION, this);
		return;
	}
	const Target target = targets_[selection];

	lldata::NpcSkinChange change;
	Textures textures = FieldTextures(change.changed);
	if (!change.changed[0] && !change.changed[1] && !change.changed[2]) {
		wxMessageBox(_("No texture was changed."), _("Body Textures"), wxICON_INFORMATION, this);
		return;
	}
	wxString missing;
	for (int part = 0; part < 3; ++part) {
		change.textures[part] = Part(textures, part);
		change.modelSpaceNormals[part] = modelSpaceNormals_[part];
		if (!change.changed[part])
			continue;
		if (change.textures[part][0].empty()) {
			wxMessageBox(wxString::Format(_("The %s needs a diffuse texture."), wxGetTranslation(kPartLabels[part])), _("Body Textures"), wxICON_ERROR, this);
			return;
		}
		for (const std::string& path : change.textures[part]) {
			std::string relative = path;
			std::replace(relative.begin(), relative.end(), '\\', '/');
			if (!path.empty() && !data_.GameFileExists("textures/" + relative))
				missing += wxString::FromUTF8(path) + "\n";
		}
	}
	if (!missing.empty()) {
		wxLogWarning("Body textures: textures not in the Data folder or its archives:\n%s", missing);
		if (wxMessageBox(_("These textures are neither loose in the Data folder nor in its archives:\n\n") + missing + _("\nSave anyway?"), _("Body Textures"), wxYES_NO | wxICON_WARNING, this) != wxYES)
			return;
	}

	std::string error;
	wxBusyCursor wait;
	if (!data_.SaveNpcSkin(npc_, change, target.path, target.create, target.create && lightCheck_->GetValue(), backupDir_, error)) {
		wxMessageBox(wxString::Format(_("The textures weren't saved:\n%s"), wxString::FromUTF8(error)), _("Body Textures"), wxICON_ERROR, this);
		return;
	}
	if (target.create && activateCheck_->GetValue() && !data_.ActivatePlugin(target.name, backupDir_, error))
		wxMessageBox(wxString::Format(_("%s was saved but not activated:\n%s"), wxString::FromUTF8(target.name), wxString::FromUTF8(error)), _("Body Textures"), wxICON_WARNING, this);
	Config.SetValue("LLPreviewer/BodyTexturesPlugin", target.name);
	savedPlugin_ = target.name;
	previewing_ = false;
	EndModal(wxID_OK);
}

void NpcSkinDialog::OnCancel(wxCommandEvent& WXUNUSED(event)) {
	EndPreview();
	EndModal(wxID_CANCEL);
}

void NpcSkinDialog::OnClose(wxCloseEvent& WXUNUSED(event)) {
	EndPreview();
	EndModal(wxID_CANCEL);
}
