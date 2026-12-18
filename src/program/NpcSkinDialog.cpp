/*
 * NpcSkinDialog — changes the body and head textures of an NPC and saves them
 * into the output mod.
 */

#include "NpcSkinDialog.h"
#include "../utils/ConfigurationManager.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>

#include <wx/filepicker.h>
#include <wx/statline.h>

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

// The path of a file or folder below `folder`, as a TXST stores it (empty for
// `folder` itself); false if it isn't in `folder`.
bool PathBelow(const std::string& path, const std::string& folder, std::string& below) {
	std::string f = path;
	std::string d = folder;
	std::replace(f.begin(), f.end(), '\\', '/');
	std::replace(d.begin(), d.end(), '\\', '/');
	while (f.size() > 1 && f.back() == '/')
		f.pop_back();
	while (d.size() > 1 && d.back() == '/')
		d.pop_back();
	if (LowerCase(f) == LowerCase(d)) {
		below.clear();
		return true;
	}
	if (f.size() > d.size() + 1 && f[d.size()] == '/' && LowerCase(f.substr(0, d.size())) == LowerCase(d)) {
		below = TxstPath(f.substr(d.size() + 1));
		return true;
	}
	// The file dialogs can return the folder's target when it is reached through a link.
	std::error_code ec;
	const auto canonicalPath = std::filesystem::weakly_canonical(std::filesystem::path(path), ec);
	const auto canonicalFolder = std::filesystem::weakly_canonical(std::filesystem::path(folder), ec);
	if (ec)
		return false;
	const auto relative = canonicalPath.lexically_relative(canonicalFolder);
	if (relative.empty() || relative.string().rfind("..", 0) == 0)
		return false;
	below = relative == "." ? std::string() : TxstPath(relative.string());
	return true;
}

// The file name of a TXST path.
std::string FileNameOf(const std::string& path) {
	return path.substr(path.find_last_of("\\/") + 1);
}

} // namespace

bool EditOutputMod(wxWindow* parent, const std::string& dataPath) {
	wxDialog dialog(parent, wxID_ANY, _("Output Mod"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
	wxBoxSizer* top = new wxBoxSizer(wxVERTICAL);
	top->Add(new wxStaticText(&dialog,
							  wxID_ANY,
							  _("Everything the editor creates goes into one folder laid out like the Data folder: its plugin and loose files such as "
								"FaceGen NIFs.\nInstall the folder as a mod with your mod manager. The plugin has to load after the plugins whose NPCs "
								"it changes.")),
			 0,
			 wxALL,
			 8);
	wxFlexGridSizer* grid = new wxFlexGridSizer(2, 6, 6);
	grid->AddGrowableCol(1, 1);
	grid->Add(new wxStaticText(&dialog, wxID_ANY, _("Folder:")), 0, wxALIGN_CENTER_VERTICAL);
	wxDirPickerCtrl* folderPicker = new wxDirPickerCtrl(&dialog,
														wxID_ANY,
														wxString::FromUTF8(Config["LLPreviewer/OutputModFolder"]),
														_("Choose the output mod folder"),
														wxDefaultPosition,
														wxSize(420, -1),
														wxDIRP_DEFAULT_STYLE | wxDIRP_USE_TEXTCTRL);
	grid->Add(folderPicker, 1, wxEXPAND);
	grid->Add(new wxStaticText(&dialog, wxID_ANY, _("Plugin:")), 0, wxALIGN_CENTER_VERTICAL);
	wxTextCtrl* pluginText = new wxTextCtrl(&dialog, wxID_ANY, wxString::FromUTF8(Config["LLPreviewer/OutputPlugin"]));
	pluginText->SetToolTip(_("File name of the plugin in the folder; without an extension it gets .esp; empty: the folder's name"));
	grid->Add(pluginText, 1, wxEXPAND);
	top->Add(grid, 0, wxEXPAND | wxLEFT | wxRIGHT, 8);
	wxCheckBox* lightCheck = new wxCheckBox(&dialog, wxID_ANY, _("Light plugin (ESL flag) when it is created"));
	lightCheck->SetValue(Config["LLPreviewer/OutputLight"] != "false");
	top->Add(lightCheck, 0, wxALL, 8);
	top->Add(dialog.CreateSeparatedButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxALL, 8);
	dialog.SetSizerAndFit(top);
	dialog.CenterOnParent();

	while (dialog.ShowModal() == wxID_OK) {
		std::string folder = folderPicker->GetPath().ToStdString(wxConvUTF8);
		while (folder.size() > 1 && (folder.back() == '/' || folder.back() == '\\'))
			folder.pop_back();
		std::string name = pluginText->GetValue().Trim().Trim(false).ToStdString(wxConvUTF8);
		std::string below;
		if (folder.empty()) {
			wxMessageBox(_("Choose the output mod folder."), _("Output Mod"), wxICON_INFORMATION, &dialog);
			continue;
		}
		if (PathBelow(folder, dataPath, below)) {
			wxMessageBox(_("The output mod has to be outside the Data folder: your mod manager installs it there."), _("Output Mod"), wxICON_ERROR, &dialog);
			continue;
		}
		if (name.empty())
			name = std::filesystem::path(folder).filename().string();
		const std::string extension = LowerCase(std::filesystem::path(name).extension().string());
		if (extension.empty())
			name += ".esp";
		if (name.find_first_of("/\\:*?\"<>|") != std::string::npos || (!extension.empty() && extension != ".esp" && extension != ".esl")) {
			wxMessageBox(_("Enter a plugin file name ending in .esp or .esl, without a folder."), _("Output Mod"), wxICON_ERROR, &dialog);
			continue;
		}
		const std::string light = lightCheck->GetValue() ? "true" : "false";
		const bool changed = folder != Config["LLPreviewer/OutputModFolder"] || name != Config["LLPreviewer/OutputPlugin"] || light != (Config["LLPreviewer/OutputLight"] == "false" ? "false" : "true");
		Config.SetValue("LLPreviewer/OutputModFolder", folder);
		Config.SetValue("LLPreviewer/OutputPlugin", name);
		Config.SetValue("LLPreviewer/OutputLight", light);
		wxLogMessage("Output mod: folder '%s', plugin %s%s", folder, name, lightCheck->GetValue() ? " (light)" : "");
		return changed;
	}
	return false;
}

NpcSkinDialog::NpcSkinDialog(wxWindow* parent,
							 lldata::LeveledListData& data,
							 const lldata::NPCEntry& npc,
							 const lldata::NpcSkinEditInfo& info,
							 const Textures& current,
							 const std::array<bool, 3>& modelSpaceNormals,
							 const std::vector<std::string>& headTextures,
							 const std::string& dataPath,
							 const std::string& backupDir,
							 std::function<void(const Textures*, const HeadTextures*)> preview)
	: wxDialog(parent, wxID_ANY, _("NPC Body Textures"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
	, data_(data)
	, npc_(npc.Key())
	, info_(info)
	, current_(current)
	, hidden_(current)
	, headTextures_(headTextures)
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
	top->Add(new wxStaticText(this, wxID_ANY, about), 0, wxLEFT | wxRIGHT | wxTOP, 8);

	// Where it is saved
	wxString output;
	if (!info.outputError.empty())
		output = wxString::Format(_("Can't save: %s"), wxString::FromUTF8(info.outputError));
	else
		output = wxString::Format(_("Saves into %s%s in the output mod %s"),
								  wxString::FromUTF8(data.GetOutputPluginName()),
								  info.outputHoldsNpc ? _(" (it has the NPC's winning record)") : wxString(),
								  wxString::FromUTF8(data.GetOutputModPath()));
	wxStaticText* outputText = new wxStaticText(this, wxID_ANY, output);
	outputText->SetToolTip(_("Change the output mod in File > Output Mod"));
	if (!info.outputError.empty())
		outputText->SetForegroundColour(*wxRED);
	top->Add(outputText, 0, wxALL, 8);

	// A folder whose textures replace the ones of the same names
	wxBoxSizer* folderSizer = new wxBoxSizer(wxHORIZONTAL);
	folderSizer->Add(new wxStaticText(this, wxID_ANY, _("Texture folder:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
	folderText_ = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_READONLY);
	folderText_->SetToolTip(_("The folder the textures below were last taken from, below the textures folder"));
	folderSizer->Add(folderText_, 1, wxALIGN_CENTER_VERTICAL);
	wxButton* folderButton = new wxButton(this, wxID_ANY, _("Choose &folder..."));
	folderButton->SetToolTip(_("Take every texture of the body, hands, feet and head whose file name is in the chosen folder from there"));
	folderButton->Bind(wxEVT_BUTTON, &NpcSkinDialog::OnChooseFolder, this);
	folderSizer->Add(folderButton, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 5);
	top->Add(folderSizer, 0, wxEXPAND | wxLEFT | wxRIGHT, 8);
	folderResult_ = new wxStaticText(this, wxID_ANY, wxEmptyString);
	top->Add(folderResult_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8);
	top->AddSpacer(8);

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

	// The head's skin: its textures are part of the FaceGen NIF, which gets a copy in the output mod
	wxStaticBoxSizer* headBox = new wxStaticBoxSizer(wxVERTICAL, this, _("Head (a copy of the FaceGen NIF)"));
	headText_ = new wxStaticText(headBox->GetStaticBox(), wxID_ANY, wxEmptyString);
	headText_->SetToolTip(wxString::Format(_("The head's textures are in the NPC's FaceGen NIF %s; replaced ones are written into a copy of it in the output mod"),
										   wxString::FromUTF8(info.faceGenNif)));
	headBox->Add(headText_, 0, wxEXPAND | wxALL, 4);
	top->Add(headBox, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
	ShowHeadTextures();

	top->Add(new wxStaticLine(this), 0, wxEXPAND | wxLEFT | wxRIGHT, 8);
	wxBoxSizer* buttons = new wxBoxSizer(wxHORIZONTAL);
	wxButton* previewButton = new wxButton(this, wxID_ANY, _("&Preview"));
	previewButton->SetToolTip(_("Show the textures on the actor without saving them"));
	previewButton->Bind(wxEVT_BUTTON, &NpcSkinDialog::OnPreview, this);
	buttons->Add(previewButton, 0);
	buttons->AddStretchSpacer();
	wxButton* save = new wxButton(this, wxID_OK, _("&Save"));
	save->Bind(wxEVT_BUTTON, &NpcSkinDialog::OnSave, this);
	if (!info.outputError.empty())
		save->Disable();
	buttons->Add(save, 0, wxRIGHT, 5);
	wxButton* cancel = new wxButton(this, wxID_CANCEL, _("Cancel"));
	cancel->Bind(wxEVT_BUTTON, &NpcSkinDialog::OnCancel, this);
	buttons->Add(cancel, 0);
	top->Add(buttons, 0, wxEXPAND | wxALL, 8);
	Bind(wxEVT_CLOSE_WINDOW, &NpcSkinDialog::OnClose, this);

	SetSizerAndFit(top);
	CenterOnParent();
}

void NpcSkinDialog::ShowHeadTextures() {
	if (info_.faceGenNif.empty()) {
		headText_->SetLabel(_("The NPC has no FaceGen NIF."));
		return;
	}
	wxString lines;
	for (auto& path : headTextures_) {
		lines += (lines.empty() ? "" : "\n") + wxString::FromUTF8(path);
		auto replacement = headReplacements_.find(LowerCase(TxstPath(path)));
		if (replacement != headReplacements_.end())
			lines += "  ->  " + wxString::FromUTF8(replacement->second);
	}
	headText_->SetLabel(lines.empty() ? _("The FaceGen NIF's head has no textures.") : lines);
}

NpcSkinDialog::Textures NpcSkinDialog::FieldTextures(std::array<bool, 3>& changed) const {
	Textures textures = hidden_;
	for (int part = 0; part < 3; ++part) {
		changed[part] = false;
		if (!info_.hasPart[part]) {
			Part(textures, part) = Part(current_, part);
			continue;
		}
		for (int field = 0; field < 4; ++field)
			Part(textures, part)[kFieldSlots[field]] = fields_[part][field]->GetValue().ToStdString(wxConvUTF8);
		for (int slot = 0; slot < 8; ++slot) {
			std::string& value = Part(textures, part)[slot];
			value = TxstPath(value);
			if (LowerCase(value) != LowerCase(TxstPath(Part(current_, part)[slot])))
				changed[part] = true;
		}
	}
	return textures;
}

void NpcSkinDialog::OnChooseFolder(wxCommandEvent& WXUNUSED(event)) {
	std::string textures = lldata::LeveledListData::ResolveCaseInsensitiveFolder(dataPath_, "textures");
	if (textures.empty())
		textures = dataPath_ + "textures";
	// Start in the folder chosen last (in this dialog, else remembered), else in the folder of the body's diffuse texture
	std::string startDir = textures;
	const std::string diffuse = TxstPath(fields_[0][0]->GetValue().ToStdString(wxConvUTF8));
	const auto slash = diffuse.find_last_of('\\');
	const std::string candidates[] = {TxstPath(folderText_->GetValue().ToStdString(wxConvUTF8)),
									  TxstPath(Config["LLPreviewer/BodyTexturesFolder"]),
									  slash != std::string::npos ? diffuse.substr(0, slash) : std::string()};
	for (std::string candidate : candidates) {
		if (candidate.empty())
			continue;
		std::replace(candidate.begin(), candidate.end(), '\\', '/');
		std::string resolved = lldata::LeveledListData::ResolveCaseInsensitiveFolder(dataPath_, "textures/" + candidate);
		if (!resolved.empty()) {
			startDir = resolved;
			break;
		}
	}
	wxDirDialog dialog(this, _("Choose a folder with textures"), wxString::FromUTF8(startDir), wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
	if (dialog.ShowModal() != wxID_OK)
		return;
	const std::string chosen = dialog.GetPath().ToStdString(wxConvUTF8);
	std::string folder;
	if (!PathBelow(chosen, textures, folder)) {
		wxLogError("Body textures: %s is not in the textures folder of the Data folder", dialog.GetPath());
		wxMessageBox(_("The folder must be in the textures folder of the Data folder."), _("Body Textures"), wxICON_ERROR, this);
		return;
	}

	// The folder's files by lower-case name
	std::map<std::string, std::string> files;
	std::error_code ec;
	for (std::filesystem::directory_iterator it(std::filesystem::path(chosen), ec), end; !ec && it != end; it.increment(ec)) {
		if (it->is_regular_file(ec))
			files[LowerCase(it->path().filename().string())] = it->path().filename().string();
	}
	if (ec) {
		wxLogError("Body textures: can't list %s: %s", dialog.GetPath(), ec.message());
		wxMessageBox(wxString::Format(_("The folder can't be read:\n%s"), wxString::FromUTF8(ec.message())), _("Body Textures"), wxICON_ERROR, this);
		return;
	}
	auto inFolder = [&](const std::string& path) -> std::string {
		auto file = files.find(LowerCase(FileNameOf(TxstPath(path))));
		if (file == files.end())
			return {};
		return folder.empty() ? file->second : folder + "\\" + file->second;
	};

	// Every texture of the body, hands and feet whose file name the folder has is taken from it
	int found = 0;
	int total = 0;
	std::vector<std::string> missing;
	auto take = [&](const std::string& path, std::string& out) {
		if (TxstPath(path).empty())
			return false;
		++total;
		std::string replacement = inFolder(path);
		if (replacement.empty()) {
			const std::string name = FileNameOf(TxstPath(path));
			if (std::find(missing.begin(), missing.end(), name) == missing.end())
				missing.push_back(name);
			return false;
		}
		++found;
		out = replacement;
		return true;
	};
	for (int part = 0; part < 3; ++part) {
		if (!info_.hasPart[part])
			continue;
		for (int field = 0; field < 4; ++field) {
			std::string replacement;
			if (take(fields_[part][field]->GetValue().ToStdString(wxConvUTF8), replacement))
				fields_[part][field]->SetValue(wxString::FromUTF8(replacement));
		}
		for (int slot = 0; slot < 8; ++slot) {
			if (std::find(std::begin(kFieldSlots), std::end(kFieldSlots), slot) == std::end(kFieldSlots))
				take(Part(hidden_, part)[slot], Part(hidden_, part)[slot]);
		}
	}

	folderText_->SetValue(wxString::FromUTF8(folder));
	Config.SetValue("LLPreviewer/BodyTexturesFolder", folder);
	wxString result = wxString::Format(_("%d of %d textures were taken from the folder."), found, total);
	if (!missing.empty()) {
		wxString names;
		for (auto& name : missing)
			names += (names.empty() ? "" : ", ") + wxString::FromUTF8(name);
		result += "\n" + wxString::Format(_("Not in the folder: %s"), names);
	}
	folderResult_->SetLabel(result);
	wxLogMessage("Body textures: folder '%s': %d of %d textures taken; not in it: %zu files", folder, found, total, missing.size());

	// The head's textures whose file names the folder has are replaced in the FaceGen copy
	int headFound = 0;
	if (!info_.faceGenNif.empty()) {
		for (auto& path : headTextures_) {
			const std::string replacement = inFolder(path);
			if (replacement.empty())
				continue;
			++headFound;
			if (LowerCase(replacement) != LowerCase(TxstPath(path)))
				headReplacements_[LowerCase(TxstPath(path))] = replacement;
		}
		result += "\n" + wxString::Format(_("Head: %d of %zu textures were taken from the folder for the FaceGen copy."), headFound, headTextures_.size());
		folderResult_->SetLabel(result);
	}
	ShowHeadTextures();

	const wxSize best = GetBestSize();
	const wxSize size = GetSize();
	SetSize(wxSize(std::max(size.x, best.x), std::max(size.y, best.y)));
	Layout();
}

void NpcSkinDialog::OnBrowse(int part, int field) {
	std::string textures = lldata::LeveledListData::ResolveCaseInsensitiveFolder(dataPath_, "textures");
	if (textures.empty())
		textures = dataPath_ + "textures";
	std::string startDir = textures;
	std::string value = TxstPath(fields_[part][field]->GetValue().ToStdString(wxConvUTF8));
	auto slash = value.find_last_of('\\');
	if (slash != std::string::npos) {
		std::string folder = value.substr(0, slash);
		std::replace(folder.begin(), folder.end(), '\\', '/');
		std::string resolved = lldata::LeveledListData::ResolveCaseInsensitiveFolder(dataPath_, "textures/" + folder);
		if (!resolved.empty())
			startDir = resolved;
	}
	wxFileDialog dialog(this, _("Choose a texture"), wxString::FromUTF8(startDir), "", _("DirectDraw Surface (*.dds)|*.dds;*.DDS"), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
	if (dialog.ShowModal() != wxID_OK)
		return;
	std::string chosen;
	if (!PathBelow(dialog.GetPath().ToStdString(wxConvUTF8), textures, chosen) || chosen.empty()) {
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
		preview_(&textures, &headReplacements_);
}

void NpcSkinDialog::EndPreview() {
	if (previewing_ && preview_)
		preview_(nullptr, nullptr);
	previewing_ = false;
}

void NpcSkinDialog::OnSave(wxCommandEvent& WXUNUSED(event)) {
	if (!info_.outputError.empty()) {
		wxMessageBox(wxString::Format(_("The textures can't be saved:\n%s"), wxString::FromUTF8(info_.outputError)), _("Body Textures"), wxICON_ERROR, this);
		return;
	}
	lldata::NpcSkinChange change;
	Textures textures = FieldTextures(change.changed);
	const bool bodyChanged = change.changed[0] || change.changed[1] || change.changed[2];
	const bool headChanged = !headReplacements_.empty();
	if (!bodyChanged && !headChanged) {
		wxMessageBox(_("No texture was changed."), _("Body Textures"), wxICON_INFORMATION, this);
		return;
	}
	wxString missing;
	auto checkExists = [&](const std::string& path) {
		std::string relative = path;
		std::replace(relative.begin(), relative.end(), '\\', '/');
		if (!path.empty() && !data_.GameFileExists("textures/" + relative))
			missing += wxString::FromUTF8(path) + "\n";
	};
	for (int part = 0; part < 3; ++part) {
		change.textures[part] = Part(textures, part);
		change.modelSpaceNormals[part] = modelSpaceNormals_[part];
		if (!change.changed[part])
			continue;
		if (change.textures[part][0].empty()) {
			wxMessageBox(wxString::Format(_("The %s needs a diffuse texture."), wxGetTranslation(kPartLabels[part])), _("Body Textures"), wxICON_ERROR, this);
			return;
		}
		for (const std::string& path : change.textures[part])
			checkExists(path);
	}
	for (auto& [old, path] : headReplacements_)
		checkExists(path);
	if (!missing.empty()) {
		wxLogWarning("Body textures: textures not in the Data folder or its archives:\n%s", missing);
		if (wxMessageBox(_("These textures are neither loose in the Data folder nor in its archives:\n\n") + missing + _("\nSave anyway?"), _("Body Textures"), wxYES_NO | wxICON_WARNING, this) != wxYES)
			return;
	}

	std::string error;
	wxBusyCursor wait;
	if (bodyChanged) {
		if (!data_.SaveNpcSkin(npc_, change, backupDir_, error)) {
			wxMessageBox(wxString::Format(_("The textures weren't saved:\n%s"), wxString::FromUTF8(error)), _("Body Textures"), wxICON_ERROR, this);
			return;
		}
		saved_ = data_.GetOutputPluginName();
	}
	if (headChanged) {
		if (!data_.SaveNpcFaceGen(npc_, headReplacements_, backupDir_, error)) {
			wxMessageBox(wxString::Format(_("The FaceGen NIF wasn't saved:\n%s"), wxString::FromUTF8(error)), _("Body Textures"), wxICON_ERROR, this);
			if (saved_.empty())
				return;
		}
		else
			saved_ += saved_.empty() ? "the FaceGen NIF" : " and the FaceGen NIF";
	}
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
