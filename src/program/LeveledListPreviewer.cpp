/*
 * LeveledListPreviewer — outfit browser and 3D preview for leveled list ESPs.
 */

#include "LeveledListPreviewer.h"
#include "../components/Anim.h"
#include "../components/PlanOutfit.h"
#include "BodySlideApp.h"
#include "NpcSkinDialog.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <unordered_set>

#include <ExtraData.hpp>
#include <Shaders.hpp>
#include <wx/dir.h>
#include <wx/filename.h>
#include <wx/listctrl.h>
#include <wx/treectrl.h>
#include <wx/wupdlock.h>

using namespace nifly;

wxDEFINE_EVENT(wxEVT_LEVELEDLIST_CLOSED, wxCommandEvent);

namespace {
// The NIF texture slot (BSShaderTextureSet) of each TXST texture: TXST order is
// diffuse, normal, environment mask, glow / subsurface, height, environment,
// multilayer, backlight / specular; NIF order is diffuse, normal, glow /
// subsurface, height, environment, environment mask, multilayer, backlight.
constexpr int kNifSlotOfTxst[8] = {0, 1, 5, 2, 3, 4, 6, 7};
} // namespace

extern ConfigurationManager Config;

// True if an ARMO with these slots only occupies the hair slots (31 hair, 41 long hair).
static bool OnlyHairSlots(const std::vector<int>& slots) {
	return !slots.empty() && std::all_of(slots.begin(), slots.end(), [](int slot) { return slot == 31 || slot == 41; });
}

// The share of the vertices of a model's shapes with a shader that are in
// shapes with the Hair Tint shader; 0 without such shapes. Shapes without a
// shader (collision, helper shapes) don't count.
static float HairTintShare(NifFile& nif) {
	size_t all = 0;
	size_t hair = 0;
	for (auto& shapeName : nif.GetShapeNames()) {
		auto* shape = nif.FindBlockByName<NiShape>(shapeName);
		NiShader* shader = shape ? nif.GetShader(shape) : nullptr;
		if (!shader)
			continue;
		const size_t vertices = shape->GetNumVertices();
		all += vertices;
		if (shader->bslspShaderType == BSLSP_HAIRTINT)
			hair += vertices;
	}
	return all > 0 ? static_cast<float>(hair) / static_cast<float>(all) : 0.0f;
}

static std::string JoinSlots(const std::vector<int>& slots) {
	std::string text;
	for (int slot : slots)
		text += (text.empty() ? "" : ",") + std::to_string(slot);
	return text;
}

// A piece on the hair slots only (its ARMO's) is a hair piece if its model
// has Hair Tint shapes, and a wig if they hold at least this share of its
// shaded vertices.
constexpr float kWigHairShare = 0.9f;

// True if a Use Any path only goes through the first variant of its gates.
static bool IsFirstVariantPath(const std::vector<std::pair<int, int>>& path) {
	return std::all_of(path.begin(), path.end(), [](const std::pair<int, int>& gate) { return gate.second == 0; });
}

// ---------------------------------------------------------------------------
// Tree item data
// ---------------------------------------------------------------------------
// Single payload type used by both the outfit and NPC trees.
//   kind == Outfit / Npc → `topIndex` is an index into filteredOutfits or
//                          filteredNpcIndices. groupId / variantIdx are -1.
//   kind == Group        → variant gate-group node. Only `groupId` is set.
//   kind == Variant      → variant slot node. `groupId` and `variantIdx` set.
//   `unavailable` true   → render greyed-out + serve a tooltip explaining why.
//   kind == DefaultOutfit → the Outfits box's "(Default outfit)" node.
//   kind == Wig*         → Wigs box entries; `formId` is the wig ARMO or the
//                          wig list LVLI, `listFormId` a list wig's list.
//   kind == Plan*        → Placement Plan entries: `planPlugin` indexes
//                          plan_.plugins, `planOutfit` that plugin's outfits;
//                          PlanErrors lists the plan files not read.
class LLTreeItemData : public wxTreeItemData {
public:
	enum class Kind { Outfit, Npc, Group, Variant, Plugin, DefaultOutfit, WigDefault, WigNone, Wig, WigList, WigListWig, PlanPlugin, PlanOutfit, PlanErrors };
	Kind kind = Kind::Outfit;
	int topIndex = -1;
	int planPlugin = -1;
	int planOutfit = -1;
	int groupId = -1;
	int variantIdx = -1;
	bool unavailable = false;
	std::string tooltip;
	lldata::FormId formId = 0;
	lldata::FormId listFormId = 0;
};

// Whether typing goes into the window: a text field that can be edited.
static bool IsTextField(const wxWindow* window) {
	if (auto* text = dynamic_cast<const wxTextCtrl*>(window))
		return text->IsEditable();
	if (auto* combo = dynamic_cast<const wxComboBox*>(window))
		return !combo->HasFlag(wxCB_READONLY);
	return dynamic_cast<const wxSearchCtrl*>(window) || dynamic_cast<const wxSpinCtrl*>(window);
}

// The Outfits boxes' first node: the selected NPC's own outfit.
static void AppendDefaultOutfitNode(wxTreeCtrl* tree, wxTreeItemId root) {
	auto* d = new LLTreeItemData();
	d->kind = LLTreeItemData::Kind::DefaultOutfit;
	d->tooltip = "The selected NPC's default outfit (DOFT)";
	tree->AppendItem(root, _("(Default outfit)"), -1, -1, d);
}

// ---------------------------------------------------------------------------
// Event tables
// ---------------------------------------------------------------------------

wxBEGIN_EVENT_TABLE(LeveledListPreviewer, wxFrame)
	EVT_CLOSE(LeveledListPreviewer::OnClose)
	EVT_MENU(LeveledListPreviewer::ID_LoadESP, LeveledListPreviewer::OnLoadESP)
	EVT_MENU(LeveledListPreviewer::ID_LoadOrder, LeveledListPreviewer::OnLoadLoadOrder)
	EVT_MENU(LeveledListPreviewer::ID_OutputMod, LeveledListPreviewer::OnOutputMod)
	EVT_MENU(LeveledListPreviewer::ID_ReloadESP, LeveledListPreviewer::OnReloadESP)
	EVT_MENU(LeveledListPreviewer::ID_OpenPlan, LeveledListPreviewer::OnOpenPlan)
	EVT_MENU(LeveledListPreviewer::ID_ClosePlan, LeveledListPreviewer::OnClosePlan)
	EVT_MENU(LeveledListPreviewer::ID_LimoFolder, LeveledListPreviewer::OnLimoFolder)
	EVT_MENU(LeveledListPreviewer::ID_BodyTextures, LeveledListPreviewer::OnBodyTextures)
	EVT_MENU(LeveledListPreviewer::ID_SaveOutfit, LeveledListPreviewer::OnSaveOutfit)
	EVT_MENU(LeveledListPreviewer::ID_ToggleUntextured, LeveledListPreviewer::OnToggleUntextured)
	EVT_MENU(LeveledListPreviewer::ID_ToggleBody, LeveledListPreviewer::OnToggleBody)
	EVT_MENU(LeveledListPreviewer::ID_ToggleWireframe, LeveledListPreviewer::OnToggleWireframe)
	EVT_MENU(LeveledListPreviewer::ID_ToggleShadows, LeveledListPreviewer::OnToggleShadows)
	EVT_MENU(LeveledListPreviewer::ID_ToggleContactShadows, LeveledListPreviewer::OnToggleContactShadows)
	EVT_TEXT_ENTER(LeveledListPreviewer::ID_HeadNPC, LeveledListPreviewer::OnHeadEntered)
	EVT_COMBOBOX(LeveledListPreviewer::ID_Preset, LeveledListPreviewer::OnPresetChanged)
	EVT_CHECKBOX(LeveledListPreviewer::ID_HighWeight, LeveledListPreviewer::OnHighWeightChanged)
	EVT_TIMER(LeveledListPreviewer::ID_ActorTimer, LeveledListPreviewer::OnActorTimer)
	EVT_IDLE(LeveledListPreviewer::OnActorIdle)
	EVT_FSWATCHER(wxID_ANY, LeveledListPreviewer::OnFileChanged)
wxEND_EVENT_TABLE()

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

LeveledListPreviewer::LeveledListPreviewer(wxEvtHandler* handler)
	: wxFrame(nullptr, wxID_ANY, _("Leveled List Previewer"), wxDefaultPosition, wxDefaultSize)
	, eventHandler(handler)
	, actorTimer_(this, ID_ActorTimer) {
	SetIcon(wxIcon(wxString::FromUTF8(Config["AppDir"]) + "/res/images/BodySlide.png", wxBITMAP_TYPE_PNG));

	// Menu bar
	wxMenuBar* menuBar = new wxMenuBar();
	wxMenu* fileMenu = new wxMenu();
	fileMenu->Append(ID_LoadESP, _("&Open ESP...\tCtrl+O"), _("Show a generated leveled list ESP on top of the active load order"));
	fileMenu->Append(ID_LoadOrder, _("&Load Order Only\tCtrl+L"), _("Show the active load order without an ESP on top"));
	fileMenu->Append(ID_ReloadESP, _("&Reload\tCtrl+R"), _("Load the load order (and the ESP on top) again"));
	fileMenu->AppendSeparator();
	fileMenu->Append(ID_OpenPlan, _("Open &Placement Plan..."), _("Review MoLLi's Placement Plan (its placements folder) in the Outfits box instead of the outfit browser"));
	fileMenu->Append(ID_ClosePlan, _("&Close Placement Plan"), _("Show the outfit browser in the Outfits box again"));
	fileMenu->Append(ID_LimoFolder, _("L&imo Staging Folder..."), _("The folder with Limo's lmm_mods.json, for sorting the plan's plugins by installation date"));
	fileMenu->AppendSeparator();
	fileMenu->Append(ID_OutputMod, _("Output &Mod..."), _("The folder (installed as a mod) and plugin everything the editor creates goes into"));
	menuBar->Append(fileMenu, _("&File"));

	wxMenu* editMenu = new wxMenu();
	editMenu->Append(ID_BodyTextures, _("NPC &Body Textures...\tCtrl+T"), _("Change the body and head textures of the selected NPC and store them in the output mod"));
	editMenu->Append(ID_SaveOutfit, _("&Save as Default Outfit\tCtrl+E"), _("Give the selected NPC, or all listed NPCs, the shown outfit with the chosen wig as their default outfit, saved into the output mod"));
	menuBar->Append(editMenu, _("&Edit"));

	wxMenu* viewMenu = new wxMenu();
	viewMenu->AppendCheckItem(ID_ToggleUntextured, _("Show &Untextured Meshes\tU"), _("Show collision and other meshes without textures"));
	viewMenu->Check(ID_ToggleUntextured, false);
	viewMenu->AppendCheckItem(ID_ToggleBody, _("Show &Body\tB"), _("Show default body, hands and feet underneath outfit"));
	viewMenu->Check(ID_ToggleBody, true);
	viewMenu->AppendCheckItem(ID_ToggleWireframe, _("&Wireframe\tF"), _("Draw the meshes as wireframes"));
	viewMenu->Check(ID_ToggleWireframe, false);
	viewMenu->AppendCheckItem(ID_ToggleShadows, _("&Shadows\tH"), _("Let the sun cast shadows where the meshes' Cast_Shadows and Receive_Shadows flags allow it"));
	viewMenu->Check(ID_ToggleShadows, Config["ShadowsEnabled"] != "false");
	viewMenu->AppendCheckItem(ID_ToggleContactShadows, _("&Contact Shadows\tC"), _("Community Shaders' screen-space shadows of the sun, as its settings have them"));
	viewMenu->Check(ID_ToggleContactShadows, Config["ContactShadowsEnabled"] != "false");
	viewMenu->AppendSeparator();
	viewMenu->Append(ID_NextOutfit, _("&Next Outfit\tAlt+Down"), _("Show the Placement Plan's next outfit, going on into the next plugin"));
	viewMenu->Append(ID_PreviousOutfit, _("&Previous Outfit\tAlt+Up"), _("Show the Placement Plan's previous outfit, going on into the previous plugin"));
	Bind(wxEVT_MENU, [this](wxCommandEvent&) { StepPlanOutfit(true); }, ID_NextOutfit);
	Bind(wxEVT_MENU, [this](wxCommandEvent&) { StepPlanOutfit(false); }, ID_PreviousOutfit);
	// A focused drop-down list would open on these keys before the menu sees them.
	Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& event) {
		const int key = event.GetKeyCode();
		const bool inTextField = IsTextField(wxWindow::FindFocus());
		if (planShown_ && event.GetModifiers() == wxMOD_ALT && (key == WXK_DOWN || key == WXK_UP)) {
			StepPlanOutfit(key == WXK_DOWN);
			if (inTextField)
				canvas->SetFocus();
			return;
		}
		// These keys end the typing; then the shortcut keys work again.
		if (inTextField && (key == WXK_RETURN || key == WXK_NUMPAD_ENTER || key == WXK_ESCAPE))
			CallAfter([this]() {
				if (canvas)
					canvas->SetFocus();
			});
		event.Skip();
	});
	// Key releases aren't seen while another window or a menu has the keyboard.
	Bind(wxEVT_ACTIVATE, [this](wxActivateEvent& event) {
		if (!event.GetActive())
			ReleaseMovementKeys();
		event.Skip();
	});
	Bind(wxEVT_MENU_OPEN, [this](wxMenuEvent& event) {
		ReleaseMovementKeys();
		event.Skip();
	});
	menuBar->Append(viewMenu, _("&View"));

	SetMenuBar(menuBar);

	// Main splitter: left panel (controls + list) | right panel (GL canvas)
	splitter = new wxSplitterWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_3D | wxSP_LIVE_UPDATE);

	// --- Left panel ---
	wxPanel* leftPanel = new wxPanel(splitter);
	wxBoxSizer* leftSizer = new wxBoxSizer(wxVERTICAL);

	// NPC head selector (shared between modes; the head ties Outfit-mode body
	// skin and is also the NPC selected in NPC mode).
	wxBoxSizer* headSizer = new wxBoxSizer(wxHORIZONTAL);
	headSizer->Add(new wxStaticText(leftPanel, wxID_ANY, _("Head:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
	headCtrl = new wxTextCtrl(leftPanel, ID_HeadNPC, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
	headCtrl->SetToolTip(_("Type an NPC editor ID or name and press Enter"));
	headSizer->Add(headCtrl, 1);
	leftSizer->Add(headSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP | wxBOTTOM, 5);

	// Preset selector + high/low weight checkbox
	wxBoxSizer* presetSizer = new wxBoxSizer(wxHORIZONTAL);
	presetSizer->Add(new wxStaticText(leftPanel, wxID_ANY, _("Preset:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
	presetCombo = new wxComboBox(leftPanel, ID_Preset, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxArrayString{}, wxCB_READONLY | wxCB_DROPDOWN);
	presetCombo->SetToolTip(_("Choose a BodySlide preset to morph the preview body"));
	presetSizer->Add(presetCombo, 1, wxRIGHT, 5);
	highWeightCheck = new wxCheckBox(leftPanel, ID_HighWeight, _("Hi"));
	highWeightCheck->SetValue(true);
	highWeightCheck->SetToolTip(_("High weight (_1) when checked, low weight (_0) when unchecked"));
	presetSizer->Add(highWeightCheck, 0, wxALIGN_CENTER_VERTICAL);
	leftSizer->Add(presetSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);

	// SMP physics toggle
	wxBoxSizer* smpSizer = new wxBoxSizer(wxHORIZONTAL);
	smpToggle_ = new wxCheckBox(leftPanel, ID_ToggleSmp, _("SMP Physics Preview"));
	smpToggle_->SetToolTip(_("Simulate cloth, hair and body physics with FSMP, as configured by the meshes' physics XML files and defaultBBPs.xml"));
	smpToggle_->Bind(wxEVT_CHECKBOX, &LeveledListPreviewer::OnToggleSmp, this);
	smpSizer->Add(smpToggle_, 0, wxALIGN_CENTER_VERTICAL);
	cbpcToggle_ = new wxCheckBox(leftPanel, ID_ToggleCbpc, _("CBPC Physics"));
	if (cbpc::Available())
		cbpcToggle_->SetToolTip(wxString::Format(_("Simulate body physics and collisions with CBPC %s, as configured by its files in Data/SKSE/Plugins; switching it on loads them again"), wxString::FromUTF8(cbpc::Version())));
	else {
		cbpcToggle_->SetToolTip(_("Built without CBPC: unpack CBPC's source archive into lib/CBPC and build again"));
		cbpcToggle_->Disable();
	}
	cbpcToggle_->Bind(wxEVT_CHECKBOX, &LeveledListPreviewer::OnToggleCbpc, this);
	smpSizer->Add(cbpcToggle_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 10);
	animToggle_ = new wxCheckBox(leftPanel, ID_ToggleAnim, _("Animation"));
	animToggle_->SetToolTip(_("Play an animation of the actor's character, resolved through the race's behavior project (default: the idle MT_Idle)"));
	animToggle_->Bind(wxEVT_CHECKBOX, &LeveledListPreviewer::OnToggleAnim, this);
	smpSizer->Add(animToggle_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 10);
	clipText_ = new wxTextCtrl(leftPanel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_READONLY);
	clipText_->SetToolTip(_("The animation that plays"));
	smpSizer->Add(clipText_, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, 5);
	clipButton_ = new wxButton(leftPanel, ID_AnimClip, _("..."), wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
	clipButton_->SetToolTip(_("Choose one of the animations of the actor's character"));
	clipButton_->Bind(wxEVT_BUTTON, &LeveledListPreviewer::OnChooseClip, this);
	clipButton_->Disable();
	smpSizer->Add(clipButton_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 2);
	pauseToggle_ = new wxCheckBox(leftPanel, ID_AnimPause, _("Pause"));
	pauseToggle_->SetToolTip(_("Hold the animation; physics keeps running"));
	pauseToggle_->Bind(wxEVT_CHECKBOX, &LeveledListPreviewer::OnTogglePause, this);
	smpSizer->Add(pauseToggle_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 5);
	leftSizer->Add(smpSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);

	// The outdoor light: time of day and the actor's facing
	wxBoxSizer* sunSizer = new wxBoxSizer(wxHORIZONTAL);
	sunSizer->Add(new wxStaticText(leftPanel, wxID_ANY, _("Sun:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
	sunTimeSlider_ = new wxSlider(leftPanel, wxID_ANY, 720, 0, 1439);
	sunTimeSlider_->SetToolTip(_("Time of day, from sunrise to sunset: the sun and the sky light of the weather SkyrimClear, as the game computes them with Community Shaders' Sky Sync"));
	sunTimeSlider_->Bind(wxEVT_SLIDER, &LeveledListPreviewer::OnSunTimeChanged, this);
	sunTimeSlider_->Disable();
	sunSizer->Add(sunTimeSlider_, 1, wxALIGN_CENTER_VERTICAL);
	sunTimeText_ = new wxStaticText(leftPanel, wxID_ANY, "00:00");
	sunSizer->Add(sunTimeText_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 5);
	sunSizer->Add(new wxStaticText(leftPanel, wxID_ANY, _("Facing:")), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 10);
	facingChoice_ = new wxChoice(leftPanel, wxID_ANY);
	for (const wxString& direction : {_("North"), _("North-east"), _("East"), _("South-east"), _("South"), _("South-west"), _("West"), _("North-west")})
		facingChoice_->Append(direction);
	facingChoice_->SetSelection(std::clamp(Config.Exists("ActorFacing") ? Config.GetIntValue("ActorFacing") : 4, 0, 7));
	facingChoice_->SetToolTip(_("The direction the actor faces in the world"));
	facingChoice_->Bind(wxEVT_CHOICE, &LeveledListPreviewer::OnFacingChanged, this);
	sunSizer->Add(facingChoice_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 5);
	leftSizer->Add(sunSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);

	// The selection boxes, stacked with dividers that can be dragged:
	// NPCs | (Outfits | Wigs). Selecting in one shows the result at once.
	listSplitter_ = new wxSplitterWindow(leftPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_3D | wxSP_LIVE_UPDATE);
	listSplitter_->SetMinimumPaneSize(80);
	listSplitter_->SetSashGravity(0.33);
	wxPanel* npcsBox = new wxPanel(listSplitter_);
	listSplitter2_ = new wxSplitterWindow(listSplitter_, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_3D | wxSP_LIVE_UPDATE);
	listSplitter2_->SetMinimumPaneSize(80);
	listSplitter2_->SetSashGravity(0.5);
	wxPanel* outfitsBox = new wxPanel(listSplitter2_);
	wxPanel* wigsBox = new wxPanel(listSplitter2_);
	auto boxTitle = [](wxWindow* parent, const wxString& text) {
		wxStaticText* title = new wxStaticText(parent, wxID_ANY, text);
		wxFont font = title->GetFont();
		font.SetWeight(wxFONTWEIGHT_BOLD);
		title->SetFont(font);
		return title;
	};

	// --- NPCs box ---
	wxBoxSizer* npcsSizer = new wxBoxSizer(wxVERTICAL);
	wxBoxSizer* npcsHeader = new wxBoxSizer(wxHORIZONTAL);
	npcsHeader->Add(boxTitle(npcsBox, _("NPCs")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
	npcSearchCtrl = new wxSearchCtrl(npcsBox, ID_NpcSearch, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
	npcSearchCtrl->SetDescriptiveText(_("Search NPCs..."));
	npcSearchCtrl->Bind(wxEVT_SEARCHCTRL_SEARCH_BTN, &LeveledListPreviewer::OnNpcSearchChanged, this);
	npcSearchCtrl->Bind(wxEVT_TEXT, &LeveledListPreviewer::OnNpcSearchChanged, this);
	npcsHeader->Add(npcSearchCtrl, 1, wxALIGN_CENTER_VERTICAL);
	npcsSizer->Add(npcsHeader, 0, wxEXPAND | wxALL, 5);

	// Filter: the plugin that defines the NPCs
	wxBoxSizer* npcPluginSizer = new wxBoxSizer(wxHORIZONTAL);
	npcPluginSizer->Add(new wxStaticText(npcsBox, wxID_ANY, _("Plugin:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
	npcPluginChoice_ = new wxChoice(npcsBox, ID_NpcPlugin);
	npcPluginChoice_->SetToolTip(_("Only list the NPCs a plugin defines (with the number of NPCs it defines)"));
	npcPluginChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
		const int selection = npcPluginChoice_->GetSelection();
		Config.SetValue("LLPreviewer/NpcPlugin", selection > 0 ? npcPluginChoices_[selection] : std::string());
		RefreshNpcList();
	});
	npcPluginSizer->Add(npcPluginChoice_, 1, wxALIGN_CENTER_VERTICAL);
	npcsSizer->Add(npcPluginSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);

	wxBoxSizer* npcFilterSizer = new wxBoxSizer(wxHORIZONTAL);
	// Humanoid-only filter — hides creatures (Ice Wraith, Wolf, Dragon, etc.).
	// A race counts as humanoid when its effective armor-race set includes
	// DefaultRace (0x19), i.e. it can wear DefaultRace-targeted ARMA worn meshes.
	npcHumanoidOnlyCheck = new wxCheckBox(npcsBox, ID_NpcHumanoidOnly, _("Humanoid only"));
	npcHumanoidOnlyCheck->SetToolTip(_("Hide creatures (Ice Wraith, Wolf, Dragon, etc.) and only list NPCs whose race shares humanoid armor compatibility with DefaultRace."));
	npcHumanoidOnlyCheck->SetValue(Config.GetIntValue("LLPreviewer/NpcHumanoidOnly") != 0);
	npcHumanoidOnlyCheck->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
		Config.SetValue("LLPreviewer/NpcHumanoidOnly", npcHumanoidOnlyCheck->GetValue() ? 1 : 0);
		RefreshNpcList();
	});
	npcFilterSizer->Add(npcHumanoidOnlyCheck, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10);
	// Female-only filter — gated on the NPC's ACBS female flag; checking this
	// hides every male NPC.
	npcFemaleOnlyCheck = new wxCheckBox(npcsBox, ID_NpcFemaleOnly, _("Female only"));
	npcFemaleOnlyCheck->SetToolTip(
		_("Hide male NPCs (ACBS female flag = 0). Male NPCs are shown with the male models and textures of their skin and outfit."));
	npcFemaleOnlyCheck->SetValue(Config.GetIntValue("LLPreviewer/NpcFemaleOnly") != 0);
	npcFemaleOnlyCheck->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
		Config.SetValue("LLPreviewer/NpcFemaleOnly", npcFemaleOnlyCheck->GetValue() ? 1 : 0);
		RefreshNpcList();
	});
	npcFilterSizer->Add(npcFemaleOnlyCheck, 0, wxALIGN_CENTER_VERTICAL);
	npcFilterSizer->AddStretchSpacer();
	bodyTexturesBtn_ = new wxButton(npcsBox, ID_BodyTextures, _("Body Textures..."));
	bodyTexturesBtn_->SetToolTip(_("Change the body and head textures of the selected NPC and store them in the output mod"));
	bodyTexturesBtn_->Bind(wxEVT_BUTTON, &LeveledListPreviewer::OnBodyTextures, this);
	bodyTexturesBtn_->Disable();
	npcFilterSizer->Add(bodyTexturesBtn_, 0, wxALIGN_CENTER_VERTICAL);
	npcsSizer->Add(npcFilterSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);

	npcList = new wxTreeCtrl(npcsBox, ID_NpcList, wxDefaultPosition, wxDefaultSize, wxTR_HAS_BUTTONS | wxTR_HIDE_ROOT | wxTR_SINGLE | wxTR_FULL_ROW_HIGHLIGHT);
	npcList->AddRoot(wxT("npcs-root"));
	npcList->Bind(wxEVT_TREE_SEL_CHANGED, &LeveledListPreviewer::OnNpcSelected, this);
	npcList->Bind(wxEVT_TREE_ITEM_GETTOOLTIP, &LeveledListPreviewer::OnTreeItemTooltip, this);
	npcsSizer->Add(npcList, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);
	npcsBox->SetSizer(npcsSizer);

	// --- Outfits box (LVLI/OTFT from the load order and the ESP on top) ---
	wxBoxSizer* outfitsSizer = new wxBoxSizer(wxVERTICAL);
	wxBoxSizer* outfitsHeader = new wxBoxSizer(wxHORIZONTAL);
	outfitsHeader->Add(boxTitle(outfitsBox, _("Outfits")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
	searchCtrl = new wxSearchCtrl(outfitsBox, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
	searchCtrl->SetDescriptiveText(_("Search outfits..."));
	searchCtrl->Bind(wxEVT_SEARCHCTRL_SEARCH_BTN, &LeveledListPreviewer::OnSearchChanged, this);
	searchCtrl->Bind(wxEVT_TEXT, &LeveledListPreviewer::OnSearchChanged, this);
	outfitsHeader->Add(searchCtrl, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
	outfitsHeader->Add(new wxStaticText(outfitsBox, wxID_ANY, _("Level:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
	levelMinSpin = new wxSpinCtrl(outfitsBox, wxID_ANY, "1", wxDefaultPosition, wxSize(60, -1), wxSP_ARROW_KEYS, 1, 100, 1);
	levelMaxSpin = new wxSpinCtrl(outfitsBox, wxID_ANY, "100", wxDefaultPosition, wxSize(60, -1), wxSP_ARROW_KEYS, 1, 100, 100);
	outfitsHeader->Add(levelMinSpin, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
	outfitsHeader->Add(new wxStaticText(outfitsBox, wxID_ANY, _("-")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
	outfitsHeader->Add(levelMaxSpin, 0, wxALIGN_CENTER_VERTICAL);
	levelMinSpin->Bind(wxEVT_SPINCTRL, &LeveledListPreviewer::OnLevelChanged, this);
	levelMaxSpin->Bind(wxEVT_SPINCTRL, &LeveledListPreviewer::OnLevelChanged, this);
	outfitsSizer->Add(outfitsHeader, 0, wxEXPAND | wxALL, 5);

	outfitList = new wxTreeCtrl(outfitsBox, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTR_HAS_BUTTONS | wxTR_HIDE_ROOT | wxTR_SINGLE | wxTR_FULL_ROW_HIGHLIGHT);
	outfitList->AddRoot(wxT("outfits-root"));
	outfitList->Bind(wxEVT_TREE_SEL_CHANGED, &LeveledListPreviewer::OnOutfitSelected, this);
	outfitList->Bind(wxEVT_TREE_ITEM_GETTOOLTIP, &LeveledListPreviewer::OnTreeItemTooltip, this);
	outfitsSizer->Add(outfitList, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);
	outfitsHeader_ = outfitsHeader;

	// The Placement Plan, shown instead of the browser while one is loaded
	planPanel_ = new wxPanel(outfitsBox);
	wxBoxSizer* planSizer = new wxBoxSizer(wxVERTICAL);
	wxBoxSizer* planHeader = new wxBoxSizer(wxHORIZONTAL);
	planHeader->Add(boxTitle(planPanel_, _("Placement Plan")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
	planSearch_ = new wxSearchCtrl(planPanel_, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
	planSearch_->SetDescriptiveText(_("Search plugins and outfits..."));
	planSearch_->Bind(wxEVT_SEARCHCTRL_SEARCH_BTN, [this](wxCommandEvent&) { SearchSoon(PlanList); });
	planSearch_->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { SearchSoon(PlanList); });
	planHeader->Add(planSearch_, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
	planVanillaCheck_ = new wxCheckBox(planPanel_, wxID_ANY, _("Vanilla"));
	planVanillaCheck_->SetToolTip(_("Show what the selected outfit takes the place of: the vanilla items of its Enchantment Sublist positions, else the vanilla entries of its leveled lists at its level"));
	planVanillaCheck_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
		// The Outfit of the selected node (an Outfit, or one of its variants)
		const wxTreeItemId root = planTree_->GetRootItem();
		wxTreeItemId item = planTree_->GetSelection();
		for (; item.IsOk() && item != root; item = planTree_->GetItemParent(item)) {
			auto* d = dynamic_cast<LLTreeItemData*>(planTree_->GetItemData(item));
			if (d && d->kind == LLTreeItemData::Kind::PlanOutfit)
				break;
		}
		if (!item.IsOk() || item == root)
			return;
		// Selecting the selected item again sends no event.
		if (planTree_->GetSelection() == item)
			SelectInOutfitsTree(planTree_, item);
		else
			planTree_->SelectItem(item);
	});
	planHeader->Add(planVanillaCheck_, 0, wxALIGN_CENTER_VERTICAL);
	planSizer->Add(planHeader, 0, wxEXPAND | wxALL, 5);
	wxBoxSizer* planOrderSizer = new wxBoxSizer(wxHORIZONTAL);
	planOrderSizer->Add(new wxStaticText(planPanel_, wxID_ANY, _("Sort plugins by:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
	planOrderChoice_ = new wxChoice(planPanel_, wxID_ANY);
	for (const wxString& order : {_("Name"), _("Installation date (newest first)"), _("Number of outfits (most first)")})
		planOrderChoice_->Append(order);
	planOrderChoice_->SetSelection(std::clamp(Config.GetIntValue("LLPreviewer/PlanOrder"), 0, 2));
	planOrderChoice_->SetToolTip(_("Installation dates come from the mod manager Limo (File > Limo Staging Folder)"));
	planOrderChoice_->Bind(wxEVT_CHOICE, &LeveledListPreviewer::OnPlanOrderChanged, this);
	planOrderSizer->Add(planOrderChoice_, 1, wxALIGN_CENTER_VERTICAL);
	planSizer->Add(planOrderSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);
	// The tree and the facts pane split the box; in a sizer the tree would take it all.
	planSplitter_ = new wxSplitterWindow(planPanel_, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_3D | wxSP_LIVE_UPDATE);
	planSplitter_->SetMinimumPaneSize(40);
	planSplitter_->SetSashGravity(1.0);
	planTree_ = new wxTreeCtrl(planSplitter_, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTR_HAS_BUTTONS | wxTR_HIDE_ROOT | wxTR_SINGLE | wxTR_FULL_ROW_HIGHLIGHT);
	planTree_->AddRoot(wxT("plan-root"));
	planTree_->Bind(wxEVT_TREE_SEL_CHANGED, &LeveledListPreviewer::OnOutfitSelected, this);
	planTree_->Bind(wxEVT_TREE_ITEM_GETTOOLTIP, &LeveledListPreviewer::OnTreeItemTooltip, this);
	planFacts_ = new wxTextCtrl(planSplitter_, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE | wxTE_READONLY);
	// The facts pane's height, from the bottom
	planSplitter_->SplitHorizontally(planTree_, planFacts_, -std::max(40, Config.GetIntValue("LLPreviewer/PlanFactsHeight", 180)));
	planSizer->Add(planSplitter_, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);
	planPanel_->SetSizer(planSizer);
	planPanel_->Hide();
	outfitsSizer->Add(planPanel_, 1, wxEXPAND);
	outfitsBox->SetSizer(outfitsSizer);

	// --- Wigs box ---
	wxBoxSizer* wigsSizer = new wxBoxSizer(wxVERTICAL);
	wxBoxSizer* wigsHeader = new wxBoxSizer(wxHORIZONTAL);
	wigsHeader->Add(boxTitle(wigsBox, _("Wigs")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
	wigSearchCtrl_ = new wxSearchCtrl(wigsBox, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
	wigSearchCtrl_->SetDescriptiveText(_("Search wigs..."));
	wigSearchCtrl_->Bind(wxEVT_SEARCHCTRL_SEARCH_BTN, &LeveledListPreviewer::OnWigSearchChanged, this);
	wigSearchCtrl_->Bind(wxEVT_TEXT, &LeveledListPreviewer::OnWigSearchChanged, this);
	wigsHeader->Add(wigSearchCtrl_, 1, wxALIGN_CENTER_VERTICAL);
	wigsSizer->Add(wigsHeader, 0, wxEXPAND | wxALL, 5);
	wigList_ = new wxTreeCtrl(wigsBox, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTR_HAS_BUTTONS | wxTR_HIDE_ROOT | wxTR_SINGLE | wxTR_FULL_ROW_HIGHLIGHT);
	wigList_->AddRoot(wxT("wigs-root"));
	wigList_->SetToolTip(_("The wig the selected NPC wears, remembered per NPC; a chosen wig replaces the wigs of the shown outfit"));
	wigList_->Bind(wxEVT_TREE_SEL_CHANGED, &LeveledListPreviewer::OnWigSelected, this);
	wigList_->Bind(wxEVT_TREE_ITEM_GETTOOLTIP, &LeveledListPreviewer::OnTreeItemTooltip, this);
	wigsSizer->Add(wigList_, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);
	wigsBox->SetSizer(wigsSizer);

	listSplitter2_->SplitHorizontally(outfitsBox, wigsBox);
	listSplitter_->SplitHorizontally(npcsBox, listSplitter2_);
	leftSizer->Add(listSplitter_, 1, wxEXPAND | wxLEFT | wxRIGHT, 5);

	// Saving the shown outfit and wig
	wxBoxSizer* saveSizer = new wxBoxSizer(wxHORIZONTAL);
	saveOutfitBtn_ = new wxButton(leftPanel, ID_SaveOutfit, _("Save as Default Outfit"));
	saveOutfitBtn_->SetToolTip(_("Give the selected NPC the shown outfit with the chosen wig as its default outfit, saved into the output mod"));
	saveOutfitBtn_->Bind(wxEVT_BUTTON, &LeveledListPreviewer::OnSaveOutfit, this);
	saveOutfitBtn_->Disable();
	saveSizer->Add(saveOutfitBtn_, 0, wxRIGHT, 10);
	saveAllListedCheck_ = new wxCheckBox(leftPanel, wxID_ANY, _("For all listed NPCs"));
	saveAllListedCheck_->SetToolTip(_("Give every NPC the NPCs box lists now (search and filters) the outfit; they share one outfit"));
	saveSizer->Add(saveAllListedCheck_, 0, wxALIGN_CENTER_VERTICAL);
	leftSizer->Add(saveSizer, 0, wxEXPAND | wxALL, 5);

	leftPanel->SetSizer(leftSizer);

	// --- Right panel: GL canvas ---
	wxPanel* rightPanel = new wxPanel(splitter);
	wxBoxSizer* rightSizer = new wxBoxSizer(wxVERTICAL);

	canvas = new LLPreviewCanvas(this, rightPanel, GLSurface::GetGLAttribs());
	context = std::make_unique<wxGLContext>(canvas, nullptr, &GLSurface::GetGLContextAttribs());

	rightSizer->Add(canvas, 1, wxEXPAND);
	rightPanel->SetSizer(rightSizer);

	// Mesh list overlay — floating panel over the GL canvas, not in sizer
	meshOverlayPanel = new wxScrolledWindow(rightPanel, wxID_ANY, wxDefaultPosition, wxSize(220, 100), wxVSCROLL | wxBORDER_SIMPLE);
	meshOverlayPanel->SetScrollRate(0, 8);
	meshOverlayPanel->Hide();

	canvas->Bind(wxEVT_SIZE, [this](wxSizeEvent& ev) {
		ev.Skip();
		RepositionMeshOverlay();
	});

	// Split
	splitter->SplitVertically(leftPanel, rightPanel, 320);
	splitter->SetMinimumPaneSize(200);

	// Status bar
	CreateStatusBar();
	SetStatusText(_("Loading the load order..."));

	// Restore last directory from config
	lastESPDirectory = wxString::FromUTF8(Config["LLPreviewer/LastESPDir"]);

	// Restore window size and position
	{
		int x = Config.GetIntValue("LLPreviewer/WindowX");
		int y = Config.GetIntValue("LLPreviewer/WindowY");
		int w = Config.GetIntValue("LLPreviewer/WindowW");
		int h = Config.GetIntValue("LLPreviewer/WindowH");
		if (w > 0 && h > 0)
			SetSize(x, y, w, h);
		else
			SetSize(wxDefaultCoord, wxDefaultCoord, 1200, 800);
		if (Config["LLPreviewer/Maximized"] == "true")
			Maximize();
	}
	{
		int sash = Config.GetIntValue("LLPreviewer/SashPos");
		splitter->SetSashPosition(sash > 0 ? sash : 320);
	}

	// Restore persisted head / preset / weight / outfit selections
	currentHeadNpc = lldata::ParseNpcKey(Config["LLPreviewer/HeadNpc"]);
	if (currentHeadNpc.first.empty() && !Config["LLPreviewer/HeadNpc"].empty())
		wxLogError("LeveledListPreviewer: LLPreviewer/HeadNpc '%s' is not an NPC", Config["LLPreviewer/HeadNpc"]);
	currentPresetName = Config["LLPreviewer/PresetName"];
	useHighWeight = (Config["LLPreviewer/HighWeight"] != "false");
	if (headCtrl && !currentHeadNpc.first.empty()) {
		// Prefer the in-game display name over the FormID.
		std::string display = lldata::NpcKeyText(currentHeadNpc);
		const lldata::NPCEntry* npc = data.FindNpc(currentHeadNpc);
		if (npc && !npc->displayName.empty())
			display = npc->displayName;
		headCtrl->SetValue(wxString::FromUTF8(display));
	}
	if (highWeightCheck)
		highWeightCheck->SetValue(useHighWeight);

	Show();
	// Else the Head field has the focus, and the shortcut keys type into it.
	canvas->SetFocus();
}

LeveledListPreviewer::~LeveledListPreviewer() {}

// ---------------------------------------------------------------------------
// GL initialization (called on first paint)
// ---------------------------------------------------------------------------

void LeveledListPreviewer::OnShown() {
	if (!context->IsOK()) {
		Destroy();
		canvas = nullptr;
		wxLogError("Leveled List Previewer: OpenGL context is not OK.");
		wxMessageBox(_("Preview failed: OpenGL context is not OK."), _("OpenGL Error"), wxICON_ERROR);
		return;
	}

	gls.Initialize(canvas, context.get());
	auto size = canvas->GetSize();
	gls.SetStartingView(Vector3(0.0f, -5.0f, -15.0f), Vector3(15.0f, 0.0f, 0.0f), size.GetWidth(), size.GetHeight(), 65.0);

	int ambient = Config.GetIntValue("Lights/Ambient");
	int frontal = Config.GetIntValue("Lights/Frontal");
	int d0 = Config.GetIntValue("Lights/Directional0");
	int d0x = Config.GetIntValue("Lights/Directional0.x");
	int d0y = Config.GetIntValue("Lights/Directional0.y");
	int d0z = Config.GetIntValue("Lights/Directional0.z");
	int d1 = Config.GetIntValue("Lights/Directional1");
	int d1x = Config.GetIntValue("Lights/Directional1.x");
	int d1y = Config.GetIntValue("Lights/Directional1.y");
	int d1z = Config.GetIntValue("Lights/Directional1.z");
	int d2 = Config.GetIntValue("Lights/Directional2");
	int d2x = Config.GetIntValue("Lights/Directional2.x");
	int d2y = Config.GetIntValue("Lights/Directional2.y");
	int d2z = Config.GetIntValue("Lights/Directional2.z");

	gls.UpdateLights(ambient,
					 frontal,
					 d0,
					 d1,
					 d2,
					 Vector3(d0x / 100.0f, d0y / 100.0f, d0z / 100.0f),
					 Vector3(d1x / 100.0f, d1y / 100.0f, d1z / 100.0f),
					 Vector3(d2x / 100.0f, d2y / 100.0f, d2z / 100.0f));

	if (lighting_.Initialize(&gls, Config["AppDir"] + "/res/shaders")) {
		lighting_.SetShadowsEnabled(GetMenuBar() && GetMenuBar()->IsChecked(ID_ToggleShadows));
		lighting_.SetContactShadowsEnabled(GetMenuBar() && GetMenuBar()->IsChecked(ID_ToggleContactShadows));
		lighting_.SetSkinRotationSource([this](Mesh* m) { return actorAnim_.SkinRotation(m); });
	}
	if (!lighting_.ContactShadowsAvailable() && GetMenuBar())
		GetMenuBar()->Enable(ID_ToggleContactShadows, false);

	if (Config.Exists("Rendering/ColorBackground")) {
		int r = Config.GetIntValue("Rendering/ColorBackground.r");
		int g = Config.GetIntValue("Rendering/ColorBackground.g");
		int b = Config.GetIntValue("Rendering/ColorBackground.b");
		gls.SetBackgroundColor(Vector3(r / 255.0f, g / 255.0f, b / 255.0f));
	}

	gls.SetPerspective(true);

	if (Config["AnimEnabled"] == "true" && animToggle_) {
		animToggle_->SetValue(true);
		animRunning_ = true;
	}
	if (Config["SmpEnabled"] == "true" && smpToggle_) {
		smpToggle_->SetValue(true);
		smpRunning_ = true;
	}
	if (Config["CbpcEnabled"] == "true" && cbpcToggle_ && cbpcToggle_->IsEnabled()) {
		cbpcToggle_->SetValue(true);
		cbpcRunning_ = true;
	}
	UpdateActorMotion();

	// The selection boxes' dividers where they were left
	if (int pos = Config.GetIntValue("LLPreviewer/NpcBoxSash"); pos > 0 && listSplitter_)
		listSplitter_->SetSashPosition(pos);
	if (int pos = Config.GetIntValue("LLPreviewer/WigBoxSash"); pos > 0 && listSplitter2_)
		listSplitter2_->SetSashPosition(pos);

	// Load the load order, with the last ESP on top if the user wants it again
	CallAfter([this]() {
		const std::string lastFile = Config["LLPreviewer/LastESPFile"];
		if (!lastFile.empty() && wxFileName::FileExists(wxString::FromUTF8(lastFile)) &&
			wxMessageBox(wxString::Format(_("Show the last ESP on top of the load order again?\n%s"), wxString::FromUTF8(lastFile)), _("Leveled List Previewer"), wxYES_NO | wxICON_QUESTION, this) == wxYES)
			LoadESPFile(lastFile);
		else
			LoadESPFile(std::string());
	});
}

// ---------------------------------------------------------------------------
// Menu actions
// ---------------------------------------------------------------------------

void LeveledListPreviewer::OnLoadESP(wxCommandEvent& WXUNUSED(event)) {
	wxFileDialog dlg(this, _("Open ESP/ESM File"), lastESPDirectory, "", "Elder Scrolls Plugin (*.esp;*.esm;*.esl)|*.esp;*.esm;*.esl", wxFD_OPEN | wxFD_FILE_MUST_EXIST);

	if (dlg.ShowModal() != wxID_OK)
		return;

	lastESPDirectory = dlg.GetDirectory();
	LoadESPFile(dlg.GetPath().ToStdString());
}

void LeveledListPreviewer::LoadESPFile(const std::string& filepath) {
	// Re-entry guard: wxLog::FlushActive() inside LoadOutfitMeshes can pump
	// the event loop and dispatch a queued CallAfter from OnFileChanged while
	// we are still mid-load. Re-entering data.LoadESP() invalidates the
	// OutfitEntry pointers the outer call is still using.
	if (isLoadingESP_) {
		wxLogMessage("LoadESPFile: reentry detected (already loading), deferring '%s'", filepath.c_str());
		if (!reloadPending_) {
			reloadPending_ = true;
			CallAfter([this, filepath]() {
				reloadPending_ = false;
				if (!isLoadingESP_)
					LoadESPFile(filepath);
			});
		}
		return;
	}
	isLoadingESP_ = true;
	struct LoadingGuard {
		bool& flag;
		~LoadingGuard() { flag = false; }
	} loadingGuard{isLoadingESP_};

	wxLogMessage("LoadESPFile: loading '%s'", filepath.c_str());

	data.SetBaseDataPath(DataPath());
	data.SetOutputMod(Config["LLPreviewer/OutputModFolder"], Config["LLPreviewer/OutputPlugin"], Config["LLPreviewer/OutputLight"] != "false");

	wxBusyCursor wait;
	// LoadESP / LoadLoadOrder replace the entries these point at.
	currentOutfit = nullptr;
	selectedOutfit_ = nullptr;
	npcDefaultOutfit_ = nullptr;
	npcDefaultWigDirty_ = true;
	npcWigSource_.reset();
	armoHairShareCache_.clear();
	wigChoicesDirty_ = true;
	skinPreview_.reset();
	headPreview_.clear();
	if (filepath.empty() ? !data.LoadLoadOrder() : !data.LoadESP(filepath)) {
		wxMessageBox(filepath.empty() ? _("Failed to load the load order.") : _("Failed to load ESP file."), _("Error"), wxICON_ERROR);
		return;
	}

	lastESPFilepath = filepath;

	// Watch the directory containing the ESP so we catch both in-place writes
	// (MODIFY) and rename-based writes (CREATE/RENAME), which is what most
	// build tools use. File-level watches miss rename-based overwrites on Linux.
	fsWatcher.reset();
	if (!filepath.empty()) {
		wxFileName espFileName = wxFileName::FileName(wxString::FromUTF8(filepath));
		fsWatcher = std::make_unique<wxFileSystemWatcher>();
		fsWatcher->SetOwner(this);
		fsWatcher->Add(wxFileName::DirName(espFileName.GetPath()), wxFSW_EVENT_MODIFY | wxFSW_EVENT_CREATE | wxFSW_EVENT_RENAME);
	}

	// Persist for next session
	Config.SetValue("LLPreviewer/LastESPFile", filepath);
	Config.SetValue("LLPreviewer/LastESPDir", lastESPDirectory.ToStdString());

	// The NPCs of the loaded plugins for the head autocomplete
	npcByDisplay.clear();
	wxArrayString npcNames;
	auto& npcs = data.GetNPCs();
	npcNames.reserve(npcs.size());
	for (size_t i = 0; i < npcs.size(); ++i) {
		npcByDisplay[npcs[i].displayName] = i;
		npcNames.push_back(wxString::FromUTF8(npcs[i].displayName));
	}
	if (headCtrl)
		headCtrl->AutoComplete(npcNames);

	// Re-sync headCtrl's text: on startup OnShown runs before the NPCs are loaded, so a
	// persisted NPC could not yet be mapped to a display name.
	if (headCtrl && !currentHeadNpc.first.empty()) {
		const lldata::NPCEntry* npc = data.FindNpc(currentHeadNpc);
		if (npc && !npc->displayName.empty())
			headCtrl->ChangeValue(wxString::FromUTF8(npc->displayName));
	}

	LoadPresetList();
	animActorDirty_ = true;
	LoadGameSky();

	if (filepath.empty())
		SetStatusText(wxString::Format(_("Loaded the load order — %s"), data.GetLoadInfo()));
	else
		SetStatusText(wxString::Format(_("Loaded %s on top of the load order — %s"), data.GetFilename(), data.GetLoadInfo()));
	// The lists, with the NPC, the outfit and the wig chosen last selected;
	// they are shown together once all three are known.
	restoringSelection_ = true;
	RefreshOutfitList();
	LoadPlacementPlan();
	RefreshNpcPluginChoice();
	RefreshNpcList();
	LoadRememberedNpcWig();
	RefreshWigList();
	{
		// The outfit chosen last (by its name), else "(Default outfit)"
		const std::string lastOutfit = Config["LLPreviewer/LastOutfit"];
		wxTreeItemId root = outfitList->GetRootItem();
		wxTreeItemIdValue pcookie;
		wxTreeItemId found;
		wxTreeItemId defaultItem = outfitList->GetFirstChild(root, pcookie);
		for (wxTreeItemId pluginItem = outfitList->GetNextChild(root, pcookie); pluginItem.IsOk() && !found.IsOk() && !lastOutfit.empty(); pluginItem = outfitList->GetNextChild(root, pcookie)) {
			wxTreeItemIdValue ocookie;
			for (wxTreeItemId child = outfitList->GetFirstChild(pluginItem, ocookie); child.IsOk(); child = outfitList->GetNextChild(pluginItem, ocookie)) {
				auto* d = dynamic_cast<LLTreeItemData*>(outfitList->GetItemData(child));
				if (!d || d->kind != LLTreeItemData::Kind::Outfit || d->topIndex < 0 || d->topIndex >= static_cast<int>(filteredOutfits.size()))
					continue;
				if (filteredOutfits[d->topIndex]->name == lastOutfit) {
					outfitList->Expand(pluginItem);
					found = child;
					break;
				}
			}
		}
		if (!found.IsOk())
			found = defaultItem;
		if (found.IsOk()) {
			outfitList->SelectItem(found);
			outfitList->EnsureVisible(found);
		}
	}
	if (planShown_)
		RestorePlanSelection();
	restoringSelection_ = false;
	UpdateBodyTexturesButton();
	if (selectedOutfit_ || !currentHeadNpc.first.empty())
		ShowOutfitSelection();
}

void LeveledListPreviewer::OnLoadLoadOrder(wxCommandEvent& WXUNUSED(event)) {
	LoadESPFile(std::string());
}

std::string LeveledListPreviewer::DataPath() const {
	std::string dataPath = Config["GameDataPath"];
	if (!dataPath.empty() && dataPath.back() != '/' && dataPath.back() != '\\')
		dataPath += '/';
	return dataPath;
}

void LeveledListPreviewer::OnOutputMod(wxCommandEvent& WXUNUSED(event)) {
	// The output plugin and files are read with the load order.
	if (EditOutputMod(this, DataPath()))
		LoadESPFile(lastESPFilepath);
}

void LeveledListPreviewer::OnReloadESP(wxCommandEvent&) {
	LoadESPFile(lastESPFilepath);
}

void LeveledListPreviewer::OnFileChanged(wxFileSystemWatcherEvent& event) {
	if (lastESPFilepath.empty())
		return;

	int type = event.GetChangeType();
	if (!((type & wxFSW_EVENT_MODIFY) || (type & wxFSW_EVENT_CREATE) || (type & wxFSW_EVENT_RENAME)))
		return;

	// Filter: only reload when our specific ESP file changed.
	// GetPath() returns the full path of the changed item when watching a directory.
	wxFileName eventFile = event.GetPath();
	wxFileName espFile = wxFileName::FileName(wxString::FromUTF8(lastESPFilepath));
	if (!eventFile.GetFullName().IsSameAs(espFile.GetFullName(), false))
		return;

	// Coalesce multiple watcher events from a single ESP rewrite (xEdit /
	// Python scripts typically emit several MODIFY+RENAME events) and skip
	// while a load is in progress to avoid re-entering data.LoadESP() while
	// LoadOutfitMeshes is still using OutfitEntry pointers.
	if (reloadPending_ || isLoadingESP_)
		return;
	reloadPending_ = true;

	// Use CallAfter so the event handler returns quickly and the file has
	// finished being written before we reload.
	CallAfter([this]() {
		reloadPending_ = false;
		if (isLoadingESP_)
			return;
		if (!lastESPFilepath.empty()) {
			wxLogMessage("OnFileChanged: auto-reloading ESP '%s'", lastESPFilepath.c_str());
			LoadESPFile(lastESPFilepath);
		}
	});
}

// ---------------------------------------------------------------------------
// Search / filter
// ---------------------------------------------------------------------------

void LeveledListPreviewer::OnSearchChanged(wxCommandEvent& WXUNUSED(event)) {
	SearchSoon(OutfitList);
}

void LeveledListPreviewer::SearchSoon(SearchedList list) {
	pendingSearches_ |= list;
	wxWakeUpIdle();
}

void LeveledListPreviewer::ApplySearches() {
	// Loading handles pending events; the lists wait for its end.
	if (!pendingSearches_ || isLoadingESP_ || showingOutfit_)
		return;
	const uint8_t searches = pendingSearches_;
	pendingSearches_ = 0;
	if (searches & PlanList)
		RefreshPlanTree();
	if (searches & NpcList)
		RefreshNpcList();
	if (searches & OutfitList)
		RefreshOutfitList();
	if (searches & WigList)
		RefreshWigList();
}

void LeveledListPreviewer::OnLevelChanged(wxSpinEvent& WXUNUSED(event)) {
	RefreshOutfitList();
}

void LeveledListPreviewer::RefreshOutfitList() {
	outfitList->DeleteAllItems();
	wxTreeItemId root = outfitList->AddRoot(wxT("outfits-root"));
	filteredOutfits.clear();

	std::string query = searchCtrl->GetValue().ToStdString();
	uint16_t minLv = static_cast<uint16_t>(levelMinSpin->GetValue());
	uint16_t maxLv = static_cast<uint16_t>(levelMaxSpin->GetValue());

	// The NPC's own outfit comes first.
	AppendDefaultOutfitNode(outfitList, root);

	// Apply search filter
	auto searchResults = data.SearchByName(query);

	// Apply level filter
	for (auto* entry : searchResults) {
		if (entry->minLevel >= minLv && entry->minLevel <= maxLv)
			filteredOutfits.push_back(entry);
	}

	// Populate tree: group outfits by source plugin so the user can see
	// which plugin contributed each entry, then individual outfits beneath.
	// Variant subtree is added lazily after the outfit is loaded (see
	// PopulateVariantSubtree).
	std::string mainPluginName;
	{
		wxFileName fn(wxString::FromUTF8(data.GetFilename()));
		mainPluginName = fn.GetFullName().ToStdString();
	}
	// Stable per-plugin order: main ESP first, then alphabetical by filename.
	std::map<std::string, std::vector<size_t>> byPlugin;
	for (size_t i = 0; i < filteredOutfits.size(); ++i) {
		const auto* e = filteredOutfits[i];
		const std::string& key = e->sourcePlugin.empty() ? std::string("<unknown>") : e->sourcePlugin;
		byPlugin[key].push_back(i);
	}
	auto appendPluginGroup = [&](const std::string& pluginKey, const std::vector<size_t>& indices) {
		wxString label = wxString::Format("%s  (%zu)", wxString::FromUTF8(pluginKey), indices.size());
		auto* pd = new LLTreeItemData();
		pd->kind = LLTreeItemData::Kind::Plugin;
		wxTreeItemId pluginItem = outfitList->AppendItem(root, label, -1, -1, pd);
		for (size_t i : indices) {
			auto* entry = filteredOutfits[i];
			wxString olabel = wxString::Format("%s  (L%d, %d/%zu)",
											   wxString::FromUTF8(entry->name),
											   entry->minLevel,
											   entry->resolvedPieceCount,
											   entry->pieces.size());
			auto* d = new LLTreeItemData();
			d->kind = LLTreeItemData::Kind::Outfit;
			d->topIndex = static_cast<int>(i);
			if (entry->resolvedPieceCount == 0) {
				d->unavailable = true;
				if (!entry->loadDiagnostics.empty())
					d->tooltip = entry->loadDiagnostics;
				else
					d->tooltip = "This outfit has no resolvable pieces (no renderable ARMOs were found).";
			}
			wxTreeItemId item = outfitList->AppendItem(pluginItem, olabel, -1, -1, d);
			if (d->unavailable)
				outfitList->SetItemTextColour(item, wxColour(150, 150, 150));
		}
	};
	auto mainIt = byPlugin.find(mainPluginName);
	if (mainIt != byPlugin.end()) {
		appendPluginGroup(mainIt->first, mainIt->second);
		byPlugin.erase(mainIt);
	}
	for (auto& kv : byPlugin)
		appendPluginGroup(kv.first, kv.second);
}

// ---------------------------------------------------------------------------
// Placement Plan
// ---------------------------------------------------------------------------

namespace {

// Names a plan Outfit across loads (LLPreviewer/LastPlanOutfit).
std::string PlanOutfitKey(const placement::PluginPlan& plugin, const placement::Outfit& outfit) {
	return plugin.plugin + "|" + (outfit.outfitRecord.empty() ? outfit.name : outfit.outfitRecord);
}

// The node whose variants ``item`` belongs to; ``item`` itself when it is no variant.
wxTreeItemId OutfitNodeOf(const wxTreeCtrl* tree, wxTreeItemId item) {
	while (item.IsOk()) {
		auto* d = dynamic_cast<LLTreeItemData*>(tree->GetItemData(item));
		if (!d || (d->kind != LLTreeItemData::Kind::Group && d->kind != LLTreeItemData::Kind::Variant))
			break;
		item = tree->GetItemParent(item);
	}
	return item;
}

// The plugin and Outfit a plan tree node names; null when the node names none of the plan.
const placement::PluginPlan* PlanPluginOf(const placement::Plan& plan, const LLTreeItemData& d) {
	return d.planPlugin >= 0 && d.planPlugin < static_cast<int>(plan.plugins.size()) ? &plan.plugins[d.planPlugin] : nullptr;
}

const placement::Outfit* PlanOutfitOf(const placement::Plan& plan, const LLTreeItemData& d) {
	const placement::PluginPlan* plugin = PlanPluginOf(plan, d);
	return plugin && d.planOutfit >= 0 && d.planOutfit < static_cast<int>(plugin->outfits.size()) ? &plugin->outfits[d.planOutfit] : nullptr;
}

std::string JoinTexts(const std::vector<std::string>& texts) {
	std::string joined;
	for (const std::string& text : texts)
		joined += (joined.empty() ? "" : ", ") + text;
	return joined;
}

// "2026-01-31 18:05", in local time
std::string DateText(std::int64_t secondsSinceEpoch) {
	const std::time_t time = static_cast<std::time_t>(secondsSinceEpoch);
	const std::tm* local = std::localtime(&time);
	char text[32];
	return local && std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", local) > 0 ? text : std::string();
}

std::string PlanPluginFacts(const placement::PluginPlan& plugin, const std::optional<std::int64_t>& installed) {
	std::string facts = plugin.plugin + "\n";
	switch (plugin.status) {
		case placement::PluginStatus::Skipped: facts += "Skipped: " + plugin.skipReason + "\n"; break;
		case placement::PluginStatus::Consolidated: facts += "Consolidated into " + plugin.consolidatedInto + "\n"; break;
		case placement::PluginStatus::Placed: facts += std::to_string(plugin.outfits.size()) + " outfits\n"; break;
	}
	if (plugin.status != placement::PluginStatus::Skipped && !plugin.skipReason.empty())
		facts += "Skipped in another shard: " + plugin.skipReason + "\n";
	if (installed)
		facts += "Installed: " + DateText(*installed) + "\n";
	if (!plugin.skippedParts.empty()) {
		facts += "\nParts in no outfit:\n";
		for (const placement::SkippedPart& part : plugin.skippedParts) {
			facts += "  " + placement::RecordText(part.editorId, part.plugin, part.formId);
			if (!part.fromPlugin.empty())
				facts += " from " + part.fromPlugin;
			facts += ": " + part.reason + "\n";
		}
	}
	return facts;
}

// Records of the load order as plan Parts.
placement::Part PartOf(const lldata::LeveledListData::ArmoRecord& armo) {
	placement::Part part;
	part.editorId = armo.editorId;
	part.plugin = armo.plugin;
	part.formId = armo.localId;
	part.slots = armo.bodySlots;
	return part;
}

// Where the vanilla items a plan Outfit replaces are found: the loaded records.
placement::VanillaRecords VanillaRecordsOf(const lldata::LeveledListData& data) {
	placement::VanillaRecords vanilla;
	vanilla.armo = [&data](const placement::RecordRef& ref) -> std::optional<placement::Part> {
		std::optional<lldata::LeveledListData::ArmoRecord> armo = data.ArmoOfRecord(ref.plugin, ref.formId);
		if (!armo)
			return std::nullopt;
		return PartOf(*armo);
	};
	vanilla.listArmors = [&data](const std::string& list) -> std::optional<std::vector<std::pair<int, placement::Part>>> {
		auto armors = data.VanillaListArmors(list);
		if (!armors)
			return std::nullopt;
		std::vector<std::pair<int, placement::Part>> parts;
		for (const auto& [level, armo] : *armors)
			parts.push_back({level, PartOf(armo)});
		return parts;
	};
	return vanilla;
}

std::string PartText(const placement::Part& part) {
	std::string text = placement::RecordText(part.editorId, part.plugin, part.formId);
	if (!part.slots.empty())
		text += ", " + placement::SlotsLabel(part.slots);
	if (!part.fromPlugin.empty())
		text += ", from " + part.fromPlugin;
	if (!part.patchedAs.empty())
		text += ", patched as " + part.patchedAs;
	return text;
}

// The facts of a plan Outfit; ``replaced``: what it takes the place of is shown.
std::string PlanOutfitFacts(const placement::PluginPlan& plugin, const placement::Outfit& outfit, const lldata::OutfitEntry& shown,
							const placement::ReplacedOutfit* replaced) {
	std::string facts = outfit.name + " (" + plugin.plugin + ")\n";
	facts += outfit.outfitGroup;
	if (!outfit.armorType.empty())
		facts += ", " + outfit.armorType;
	if (outfit.tier)
		facts += ", tier " + std::to_string(*outfit.tier);
	facts += ", level " + std::to_string(outfit.level) + "\n";
	if (!outfit.clothingGroup.empty())
		facts += "Clothing group: " + outfit.clothingGroup + "\n";
	if (!outfit.school.empty())
		facts += "School: " + outfit.school + "\n";
	if (replaced) {
		facts += "\nShown: the vanilla items it takes the place of\n";
		for (const std::string& note : replaced->notes)
			facts += "  " + note + "\n";
		for (const placement::Part& part : replaced->outfit.parts)
			facts += "  " + PartText(part) + "\n";
		if (replaced->outfit.parts.empty())
			facts += "  (none)\n";
	}
	if (!shown.loadDiagnostics.empty())
		facts += "\n" + shown.loadDiagnostics + "\n";
	if (!outfit.why.empty()) {
		facts += "\nWhy:\n";
		for (const std::string& reason : outfit.why)
			facts += "  " + reason + "\n";
	}
	facts += "\nParts:\n";
	for (const placement::Part& part : outfit.parts)
		facts += "  " + PartText(part) + "\n";
	if (!outfit.enchantmentSublists.empty()) {
		facts += "\nEnchantment Sublists:\n";
		for (const placement::SublistPosition& sublist : outfit.enchantmentSublists) {
			facts += "  " + sublist.list + " #" + std::to_string(sublist.position);
			if (sublist.level)
				facts += ", level " + std::to_string(*sublist.level);
			if (!sublist.school.empty())
				facts += ", " + sublist.school;
			if (sublist.vanillaItem)
				facts += ", instead of " + placement::RecordText(sublist.vanillaItem->editorId, sublist.vanillaItem->plugin, sublist.vanillaItem->formId);
			facts += "\n";
		}
	}
	if (!outfit.leveledLists.empty())
		facts += "\nLeveled lists: " + JoinTexts(outfit.leveledLists) + "\n";
	if (!outfit.generatedLists.empty())
		facts += "Generated lists: " + JoinTexts(outfit.generatedLists) + "\n";
	facts += "Outfit record: " + outfit.outfitRecord + "\n";
	return facts;
}

} // namespace

wxTreeCtrl* LeveledListPreviewer::OutfitsTree() const {
	return planShown_ ? planTree_ : outfitList;
}

void LeveledListPreviewer::OnOpenPlan(wxCommandEvent& WXUNUSED(event)) {
	wxDirDialog dlg(this, _("Choose MoLLi's placements folder"), wxString::FromUTF8(Config["LLPreviewer/LastPlacementsDir"]), wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
	if (dlg.ShowModal() != wxID_OK)
		return;
	const std::string dir(dlg.GetPath().ToUTF8());
	Config.SetValue("LLPreviewer/PlacementsDir", dir);
	Config.SetValue("LLPreviewer/LastPlacementsDir", dir);
	LoadPlacementPlan();
	restoringSelection_ = true;
	RestorePlanSelection();
	restoringSelection_ = false;
	ShowOutfitSelection();
}

void LeveledListPreviewer::OnClosePlan(wxCommandEvent& WXUNUSED(event)) {
	Config.SetValue("LLPreviewer/PlacementsDir", std::string());
	LoadPlacementPlan();
	// The browser's selection is shown again.
	selectedOutfit_ = nullptr;
	wxTreeItemId selection = outfitList->GetSelection();
	auto* d = selection.IsOk() ? dynamic_cast<LLTreeItemData*>(outfitList->GetItemData(selection)) : nullptr;
	if (d && d->kind == LLTreeItemData::Kind::Outfit && !d->unavailable && d->topIndex >= 0 && d->topIndex < static_cast<int>(filteredOutfits.size()))
		selectedOutfit_ = filteredOutfits[d->topIndex];
	ShowOutfitSelection();
}

void LeveledListPreviewer::LoadPlacementPlan() {
	ReleasePlanEntry();
	plan_ = placement::Plan();
	planMissingParts_.clear();
	const std::string dir = Config["LLPreviewer/PlacementsDir"];
	if (dir.empty()) {
		RefreshPlanTree();
		planFacts_->Clear();
		ShowPlanInOutfitsBox(false);
		return;
	}
	plan_ = placement::LoadPlan(std::filesystem::u8path(dir));
	size_t outfits = 0;
	size_t placed = 0;
	size_t incomplete = 0;
	for (const placement::PluginPlan& plugin : plan_.plugins) {
		outfits += plugin.outfits.size();
		if (plugin.status == placement::PluginStatus::Placed)
			++placed;
		// The Parts the load order doesn't have, per Outfit
		std::vector<std::string>& missing = planMissingParts_.emplace_back(plugin.outfits.size());
		for (size_t o = 0; o < plugin.outfits.size(); ++o) {
			for (const placement::Part& part : plugin.outfits[o].parts)
				if (!data.ArmoOfRecord(part.plugin, part.formId))
					missing[o] += (missing[o].empty() ? "" : "; ") + placement::RecordText(part.editorId, part.plugin, part.formId);
			if (!missing[o].empty()) {
				++incomplete;
				wxLogWarning("Placement Plan: %s, outfit '%s': Parts not in the load order: %s", plugin.plugin, plugin.outfits[o].name, missing[o]);
			}
		}
	}
	wxLogMessage("Placement Plan: %zu plugins (%zu placed), %zu outfits (%zu with Parts not in the load order) from '%s'", plan_.plugins.size(), placed, outfits, incomplete, dir);
	for (const std::string& error : plan_.errors)
		wxLogWarning("Placement Plan: %s", error);
	ReadInstallDates();
	RefreshPlanTree();
	planFacts_->ChangeValue(wxString::Format(_("%zu plugins, %zu of them placed, with %zu outfits (%zu with Parts not in the load order)"), plan_.plugins.size(), placed, outfits, incomplete));
	ShowPlanInOutfitsBox(true);
}

void LeveledListPreviewer::ShowPlanInOutfitsBox(bool show) {
	planShown_ = show;
	wxWindow* box = planPanel_->GetParent();
	box->GetSizer()->Show(outfitsHeader_, !show, /*recursive*/ true);
	outfitList->Show(!show);
	planPanel_->Show(show);
	box->Layout();
	if (GetMenuBar())
		for (int id : {ID_ClosePlan, ID_NextOutfit, ID_PreviousOutfit})
			GetMenuBar()->Enable(id, show);
}

void LeveledListPreviewer::RefreshPlanTree() {
	// Unless it is frozen, the tree lays all its items out again for each plugin expanded below.
	wxWindowUpdateLocker locker(planTree_);
	{
		// Some ports select while deleting; the old nodes may name another plan.
		wxEventBlocker blocker(planTree_, wxEVT_TREE_SEL_CHANGED);
		planTree_->DeleteAllItems();
	}
	wxTreeItemId root = planTree_->AddRoot(wxT("plan-root"));
	AppendDefaultOutfitNode(planTree_, root);
	if (!plan_.errors.empty()) {
		auto* d = new LLTreeItemData();
		d->kind = LLTreeItemData::Kind::PlanErrors;
		d->tooltip = "Plan files the viewer couldn't read";
		wxTreeItemId item = planTree_->AppendItem(root, wxString::Format(_("(%zu plan files not read)"), plan_.errors.size()), -1, -1, d);
		planTree_->SetItemTextColour(item, wxColour(190, 40, 40));
	}

	// A plugin is listed if its name or one of its outfits matches the search.
	const wxString query = planSearch_->GetValue().Lower();
	auto matches = [&](const std::string& text) { return query.empty() || wxString::FromUTF8(text).Lower().Contains(query); };
	std::vector<placement::ListedPlugin> listed;
	std::vector<std::vector<size_t>> listedOutfits(plan_.plugins.size());
	for (size_t p = 0; p < plan_.plugins.size(); ++p) {
		const placement::PluginPlan& plugin = plan_.plugins[p];
		const bool pluginMatches = matches(plugin.plugin);
		std::vector<size_t>& shown = listedOutfits[p];
		for (size_t o = 0; o < plugin.outfits.size(); ++o)
			if (pluginMatches || matches(plugin.outfits[o].name) || matches(plugin.outfits[o].outfitRecord))
				shown.push_back(o);
		if (pluginMatches || !shown.empty())
			listed.push_back({p, plugin.plugin, shown.size(), installDates_.Of(plugin.plugin)});
	}
	placement::SortPlugins(listed, PlanOrder());

	for (const placement::ListedPlugin& entry : listed) {
		const size_t p = entry.index;
		const placement::PluginPlan& plugin = plan_.plugins[p];
		const std::vector<size_t>& shown = listedOutfits[p];
		auto* pd = new LLTreeItemData();
		pd->kind = LLTreeItemData::Kind::PlanPlugin;
		pd->planPlugin = static_cast<int>(p);
		wxString label;
		switch (plugin.status) {
			case placement::PluginStatus::Skipped:
				label = wxString::Format(_("%s  (skipped)"), wxString::FromUTF8(plugin.plugin));
				pd->tooltip = plugin.skipReason;
				break;
			case placement::PluginStatus::Consolidated:
				label = wxString::Format(_("%s  (in %s)"), wxString::FromUTF8(plugin.plugin), wxString::FromUTF8(plugin.consolidatedInto));
				pd->tooltip = "Its outfits are made with " + plugin.consolidatedInto;
				break;
			case placement::PluginStatus::Placed: label = wxString::Format("%s  (%zu)", wxString::FromUTF8(plugin.plugin), shown.size()); break;
		}
		wxTreeItemId pluginItem = planTree_->AppendItem(root, label, -1, -1, pd);
		if (plugin.status != placement::PluginStatus::Placed)
			planTree_->SetItemTextColour(pluginItem, wxColour(150, 150, 150));

		for (size_t o : shown) {
			const placement::Outfit& outfit = plugin.outfits[o];
			auto* d = new LLTreeItemData();
			d->kind = LLTreeItemData::Kind::PlanOutfit;
			d->planPlugin = static_cast<int>(p);
			d->planOutfit = static_cast<int>(o);
			d->tooltip = outfit.outfitRecord;
			const std::string& missing = planMissingParts_[p][o];
			if (!missing.empty())
				d->tooltip += "\nParts not in the load order: " + missing;
			const std::string& kind = outfit.armorType.empty() ? outfit.outfitGroup : outfit.armorType;
			wxTreeItemId item = planTree_->AppendItem(pluginItem, wxString::Format("%s  (L%d, %s)", wxString::FromUTF8(outfit.name), outfit.level, wxString::FromUTF8(kind)), -1, -1, d);
			if (!missing.empty())
				planTree_->SetItemTextColour(item, wxColour(150, 150, 150));
		}
		if (!query.empty() && !shown.empty())
			planTree_->Expand(pluginItem);
	}
}

placement::PluginOrder LeveledListPreviewer::PlanOrder() const {
	return static_cast<placement::PluginOrder>(planOrderChoice_->GetSelection());
}

void LeveledListPreviewer::OnPlanOrderChanged(wxCommandEvent& WXUNUSED(event)) {
	if (PlanOrder() == placement::PluginOrder::Installed && Config["LLPreviewer/LimoStagingDir"].empty() && !ChooseLimoFolder()) {
		planOrderChoice_->SetSelection(std::clamp(Config.GetIntValue("LLPreviewer/PlanOrder"), 0, 2));
		return;
	}
	Config.SetValue("LLPreviewer/PlanOrder", planOrderChoice_->GetSelection());
	ReadInstallDates();
	ReorderPlanTree();
}

void LeveledListPreviewer::OnLimoFolder(wxCommandEvent& WXUNUSED(event)) {
	if (!ChooseLimoFolder() || PlanOrder() != placement::PluginOrder::Installed)
		return;
	ReadInstallDates();
	ReorderPlanTree();
}

bool LeveledListPreviewer::ChooseLimoFolder() {
	wxDirDialog dlg(this, _("Choose Limo's staging folder (the one with lmm_mods.json)"), wxString::FromUTF8(Config["LLPreviewer/LimoStagingDir"]), wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
	if (dlg.ShowModal() != wxID_OK)
		return false;
	Config.SetValue("LLPreviewer/LimoStagingDir", std::string(dlg.GetPath().ToUTF8()));
	return true;
}

void LeveledListPreviewer::ReadInstallDates() {
	installDates_ = placement::InstallDates();
	if (PlanOrder() != placement::PluginOrder::Installed || plan_.plugins.empty())
		return;
	wxBusyCursor wait;
	installDates_ = placement::LoadInstallDates(std::filesystem::u8path(DataPath()), std::filesystem::u8path(Config["LLPreviewer/LimoStagingDir"]));
	for (const std::string& error : installDates_.errors)
		wxLogWarning("Installation dates: %s", error);
	std::vector<std::string> undated;
	for (const placement::PluginPlan& plugin : plan_.plugins)
		if (!installDates_.Of(plugin.plugin))
			undated.push_back(plugin.plugin);
	wxLogMessage("Installation dates: %zu of the plan's %zu plugins have one", plan_.plugins.size() - undated.size(), plan_.plugins.size());
	if (undated.empty())
		return;
	wxLogWarning("Installation dates: none for %s", JoinTexts(undated));
	SetStatusText(wxString::Format(_("%zu of %zu plugins have no installation date and are listed last; see the log"), undated.size(), plan_.plugins.size()));
}

void LeveledListPreviewer::ReorderPlanTree() {
	auto dataOf = [this](const wxTreeItemId& item) { return dynamic_cast<LLTreeItemData*>(planTree_->GetItemData(item)); };
	const wxTreeItemId selected = OutfitNodeOf(planTree_, planTree_->GetSelection());
	const LLTreeItemData* d = selected.IsOk() ? dataOf(selected) : nullptr;
	const std::optional<LLTreeItemData> old = d ? std::optional<LLTreeItemData>(*d) : std::nullopt;
	RefreshPlanTree();
	if (!old)
		return;

	wxTreeItemId found;
	auto findIn = [&](const wxTreeItemId& parent) {
		wxTreeItemIdValue cookie;
		for (wxTreeItemId item = planTree_->GetFirstChild(parent, cookie); item.IsOk() && !found.IsOk(); item = planTree_->GetNextChild(parent, cookie)) {
			const LLTreeItemData* data = dataOf(item);
			if (data && data->kind == old->kind && data->planPlugin == old->planPlugin && data->planOutfit == old->planOutfit)
				found = item;
		}
	};
	const wxTreeItemId root = planTree_->GetRootItem();
	findIn(root);
	wxTreeItemIdValue cookie;
	for (wxTreeItemId item = planTree_->GetFirstChild(root, cookie); item.IsOk() && !found.IsOk(); item = planTree_->GetNextChild(root, cookie))
		findIn(item);
	if (!found.IsOk())
		return;
	{
		// The outfit is on display already.
		wxEventBlocker blocker(planTree_, wxEVT_TREE_SEL_CHANGED);
		planTree_->SelectItem(found);
	}
	if (old->kind == LLTreeItemData::Kind::PlanOutfit || old->kind == LLTreeItemData::Kind::DefaultOutfit) {
		PopulateVariantSubtree(planTree_, found);
		planTree_->Expand(found);
	}
	planTree_->EnsureVisible(found);
}

void LeveledListPreviewer::StepPlanOutfit(bool forward) {
	if (!planShown_ || showingOutfit_ || isLoadingESP_)
		return;
	ApplySearches();
	const wxTreeItemId selected = OutfitNodeOf(planTree_, planTree_->GetSelection());

	// The listed Outfits, and how many of them are above the selection
	std::vector<wxTreeItemId> outfits;
	size_t above = 0;
	bool onOutfit = false;
	const wxTreeItemId root = planTree_->GetRootItem();
	wxTreeItemIdValue cookie;
	for (wxTreeItemId item = planTree_->GetFirstChild(root, cookie); item.IsOk(); item = planTree_->GetNextChild(root, cookie)) {
		if (item == selected)
			above = outfits.size();
		wxTreeItemIdValue outfitCookie;
		for (wxTreeItemId child = planTree_->GetFirstChild(item, outfitCookie); child.IsOk(); child = planTree_->GetNextChild(item, outfitCookie)) {
			auto* d = dynamic_cast<LLTreeItemData*>(planTree_->GetItemData(child));
			if (!d || d->kind != LLTreeItemData::Kind::PlanOutfit)
				continue;
			if (child == selected) {
				above = outfits.size();
				onOutfit = true;
			}
			outfits.push_back(child);
		}
	}
	const std::optional<size_t> next = placement::StepOutfit(outfits.size(), above, onOutfit, forward);
	if (!next || outfits[*next] == selected)
		return;
	planTree_->SelectItem(outfits[*next]);
	// The variants below the Outfit left behind belong to the one shown before.
	if (onOutfit)
		planTree_->DeleteChildren(selected);
	planTree_->EnsureVisible(outfits[*next]);
}

void LeveledListPreviewer::RestorePlanSelection() {
	const std::string last = Config["LLPreviewer/LastPlanOutfit"];
	wxTreeItemId root = planTree_->GetRootItem();
	wxTreeItemIdValue pluginCookie;
	wxTreeItemId found = planTree_->GetFirstChild(root, pluginCookie); // "(Default outfit)"
	bool isLast = false;
	for (wxTreeItemId pluginItem = planTree_->GetNextChild(root, pluginCookie); pluginItem.IsOk() && !isLast && !last.empty(); pluginItem = planTree_->GetNextChild(root, pluginCookie)) {
		wxTreeItemIdValue outfitCookie;
		for (wxTreeItemId child = planTree_->GetFirstChild(pluginItem, outfitCookie); child.IsOk() && !isLast; child = planTree_->GetNextChild(pluginItem, outfitCookie)) {
			auto* d = dynamic_cast<LLTreeItemData*>(planTree_->GetItemData(child));
			const placement::Outfit* outfit = d && d->kind == LLTreeItemData::Kind::PlanOutfit ? PlanOutfitOf(plan_, *d) : nullptr;
			if (outfit && PlanOutfitKey(*PlanPluginOf(plan_, *d), *outfit) == last) {
				planTree_->Expand(pluginItem);
				found = child;
				isLast = true;
			}
		}
	}
	if (!found.IsOk())
		return;
	// Selecting the selected item again sends no event.
	if (planTree_->GetSelection() == found)
		SelectInOutfitsTree(planTree_, found);
	else
		planTree_->SelectItem(found);
	planTree_->EnsureVisible(found);
}

void LeveledListPreviewer::ReleasePlanEntry() {
	if (!planEntry_)
		return;
	if (currentOutfit == planEntry_.get())
		ClearOutfitMeshes();
	if (selectedOutfit_ == planEntry_.get())
		selectedOutfit_ = nullptr;
	planEntry_.reset();
}

// ---------------------------------------------------------------------------
// NPC list / NPC mode
// ---------------------------------------------------------------------------

void LeveledListPreviewer::RefreshNpcList() {
	if (!npcList)
		return;
	npcList->DeleteAllItems();
	filteredNpcIndices.clear();

	std::string query = npcSearchCtrl ? npcSearchCtrl->GetValue().ToStdString() : "";
	std::string queryLower = query;
	std::transform(queryLower.begin(), queryLower.end(), queryLower.begin(), [](unsigned char c) { return std::tolower(c); });

	bool humanoidOnly = npcHumanoidOnlyCheck && npcHumanoidOnlyCheck->GetValue();
	bool femaleOnly = npcFemaleOnlyCheck && npcFemaleOnlyCheck->GetValue();
	// Cache "is humanoid?" per race id across this refresh so we don't walk
	// the skin-ARMO chain once per NPC. A race counts as humanoid when its
	// effective armor-race set includes DefaultRace (0x19) — i.e. it can wear
	// the same ARMA worn meshes as a default human.
	constexpr uint32_t DEFAULT_RACE_FID = 0x00000019;
	std::unordered_map<lldata::FormId, bool> raceIsHumanoid;
	auto checkHumanoid = [&](lldata::FormId raceFid) -> bool {
		if (raceFid == 0)
			return false;
		auto it = raceIsHumanoid.find(raceFid);
		if (it != raceIsHumanoid.end())
			return it->second;
		auto effRaces = data.GetEffectiveArmorRaces(raceFid);
		bool human = effRaces.count(DEFAULT_RACE_FID) != 0;
		raceIsHumanoid[raceFid] = human;
		return human;
	};

	const int pluginSelection = npcPluginChoice_ ? npcPluginChoice_->GetSelection() : wxNOT_FOUND;
	std::string pluginFilter = pluginSelection > 0 ? npcPluginChoices_[pluginSelection] : std::string();
	std::transform(pluginFilter.begin(), pluginFilter.end(), pluginFilter.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	auto& npcs = data.GetNPCs();
	wxTreeItemId root = npcList->AddRoot(wxT("npcs-root"));
	wxTreeItemId selectedNode;
	for (size_t i = 0; i < npcs.size(); ++i) {
		const auto& n = npcs[i];
		if (!pluginFilter.empty() && n.Key().first != pluginFilter)
			continue;
		if (!queryLower.empty()) {
			std::string hay = n.displayName + " " + n.editorId + " " + n.fullName;
			std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) { return std::tolower(c); });
			if (hay.find(queryLower) == std::string::npos)
				continue;
		}
		if (humanoidOnly) {
			auto effRace = data.GetEffectiveNpcRace(n.Key());
			if (!checkHumanoid(effRace.formId))
				continue;
		}
		if (femaleOnly && !n.isFemale)
			continue;
		filteredNpcIndices.push_back(i);

		std::string label = !n.fullName.empty() ? n.fullName + " (" + n.editorId + ")" : n.editorId;
		if (!n.plugin.empty())
			label += "  [" + n.plugin + "]";
		auto* d = new LLTreeItemData();
		d->kind = LLTreeItemData::Kind::Npc;
		d->topIndex = static_cast<int>(filteredNpcIndices.size() - 1);
		wxTreeItemId item = npcList->AppendItem(root, wxString::FromUTF8(label), -1, -1, d);
		if (!currentHeadNpc.first.empty() && n.Key() == currentHeadNpc)
			selectedNode = item;
	}

	if (selectedNode.IsOk()) {
		// A search or filter only marks the NPC again, it is on display already.
		std::optional<wxEventBlocker> blocker;
		if (!restoringSelection_)
			blocker.emplace(npcList, wxEVT_TREE_SEL_CHANGED);
		npcList->SelectItem(selectedNode);
		npcList->EnsureVisible(selectedNode);
	}
}

void LeveledListPreviewer::OnNpcSearchChanged(wxCommandEvent& WXUNUSED(event)) {
	SearchSoon(NpcList);
}

void LeveledListPreviewer::OnNpcSelected(wxTreeEvent& event) {
	wxTreeItemId id = event.GetItem();
	if (!id.IsOk())
		return;
	auto* d = dynamic_cast<LLTreeItemData*>(npcList->GetItemData(id));
	if (!d)
		return;

	if (d->kind != LLTreeItemData::Kind::Npc || d->topIndex < 0 || d->topIndex >= static_cast<int>(filteredNpcIndices.size()))
		return;
	size_t idx = filteredNpcIndices[d->topIndex];
	auto& npcs = data.GetNPCs();
	if (idx >= npcs.size())
		return;
	// The list follows an NPC chosen elsewhere (Head field): nothing to load again.
	if (restoringSelection_ && npcs[idx].Key() == currentHeadNpc && !headShapeNames.empty())
		return;
	SelectNpc(npcs[idx], /*showOutfit*/ !restoringSelection_);
}

void LeveledListPreviewer::UpdateBodyTexturesButton() {
	const bool npcShown = !currentHeadNpc.first.empty() && data.FindNpc(currentHeadNpc) != nullptr;
	if (bodyTexturesBtn_)
		bodyTexturesBtn_->Enable(npcShown);
	if (saveOutfitBtn_)
		saveOutfitBtn_->Enable(npcShown);
	if (GetMenuBar()) {
		GetMenuBar()->Enable(ID_BodyTextures, npcShown);
		GetMenuBar()->Enable(ID_SaveOutfit, npcShown);
	}
}

void LeveledListPreviewer::RefreshNpcPluginChoice() {
	if (!npcPluginChoice_)
		return;
	// The plugins that define NPCs, in load order, with their numbers of NPCs
	std::map<std::string, std::pair<std::string, size_t>> plugins; // lower-case name → (name, NPCs)
	for (auto& npc : data.GetNPCs()) {
		auto& entry = plugins[npc.Key().first];
		entry.first = npc.plugin;
		++entry.second;
	}
	std::vector<std::pair<size_t, std::string>> ordered;
	std::map<std::string, size_t> rank;
	const auto& loadOrder = data.GetEngineLoadOrder();
	for (size_t i = 0; i < loadOrder.size(); ++i) {
		std::string lower = loadOrder[i].name;
		std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		rank[lower] = i;
	}
	for (auto& [lower, entry] : plugins)
		ordered.emplace_back(rank.count(lower) ? rank[lower] : loadOrder.size(), lower);
	std::sort(ordered.begin(), ordered.end());

	std::string remembered = Config["LLPreviewer/NpcPlugin"];
	std::transform(remembered.begin(), remembered.end(), remembered.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	npcPluginChoice_->Clear();
	npcPluginChoices_.clear();
	npcPluginChoice_->Append(wxString::Format(_("All plugins (%zu NPCs)"), data.GetNPCs().size()));
	npcPluginChoices_.emplace_back();
	int selection = 0;
	for (auto& [position, lower] : ordered) {
		const auto& entry = plugins[lower];
		if (lower == remembered)
			selection = static_cast<int>(npcPluginChoices_.size());
		npcPluginChoice_->Append(wxString::Format("%s (%zu)", wxString::FromUTF8(entry.first), entry.second));
		npcPluginChoices_.push_back(entry.first);
	}
	npcPluginChoice_->SetSelection(selection);
}

void LeveledListPreviewer::ResolveNpcSkinTextures() {
	npcBodyPartTextures = data.ResolveNpcBodyPartTextures(currentHeadNpc);
	if (skinPreview_)
		npcBodyPartTextures = *skinPreview_;
	hasNpcSkinTextures = !npcBodyPartTextures.body[0].empty() || !npcBodyPartTextures.hands[0].empty() || !npcBodyPartTextures.feet[0].empty();
}

void LeveledListPreviewer::OnBodyTextures(wxCommandEvent& WXUNUSED(event)) {
	if (currentHeadNpc.first.empty() || !data.FindNpc(currentHeadNpc)) {
		wxMessageBox(_("Select an NPC first."), _("Body Textures"), wxICON_INFORMATION, this);
		return;
	}
	// Everything the editor saves goes into the output mod; it is read with the load order.
	if (data.OutputPluginPath().empty()) {
		if (!EditOutputMod(this, DataPath()))
			return;
		LoadESPFile(lastESPFilepath);
	}
	const lldata::NPCEntry* npc = data.FindNpc(currentHeadNpc);
	if (!npc) {
		wxLogError("Body textures: the NPC %s isn't loaded any more", lldata::NpcKeyText(currentHeadNpc));
		return;
	}
	lldata::NpcSkinEditInfo info;
	{
		wxBusyCursor wait;
		info = data.GetNpcSkinEditInfo(currentHeadNpc);
	}
	if (!info.error.empty()) {
		wxMessageBox(wxString::Format(_("The body textures of this NPC can't be changed:\n%s"), wxString::FromUTF8(info.error)), _("Body Textures"), wxICON_ERROR, this);
		return;
	}

	// The texture sets the NPC shows: its skin's, else the ones of the body NIFs.
	lldata::LeveledListData::BodyPartTextures current = data.ResolveNpcBodyPartTextures(currentHeadNpc);
	std::array<bool, 3> modelSpace{};
	const int slots[3] = {32, 33, 37};
	for (int part = 0; part < 3; ++part) {
		auto& textures = part == 0 ? current.body : part == 1 ? current.hands : current.feet;
		for (auto& name : bodyShapeNames) {
			auto slot = bodyShapeSourceSlot.find(name);
			auto tinted = shapeIsSkinTinted.find(name);
			if (slot == bodyShapeSourceSlot.end() || slot->second != slots[part] || tinted == shapeIsSkinTinted.end() || !tinted->second)
				continue;
			modelSpace[part] = bodyShapeModelSpace_[name];
			auto nifTextures = shapeTexFiles.find(name);
			if (!textures[0].empty() || nifTextures == shapeTexFiles.end())
				break;
			for (int i = 0; i < 8; ++i) {
				std::string path = nifTextures->second.size() > static_cast<size_t>(kNifSlotOfTxst[i]) ? nifTextures->second[kNifSlotOfTxst[i]] : std::string();
				std::replace(path.begin(), path.end(), '\\', '/');
				std::string lower = path;
				std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				auto pos = lower.rfind("/textures/");
				if (pos != std::string::npos)
					path = path.substr(pos + 10);
				else if (lower.rfind("textures/", 0) == 0)
					path = path.substr(9);
				std::replace(path.begin(), path.end(), '/', '\\');
				textures[i] = path;
			}
			break;
		}
	}

	// The textures of the head's skin, as the FaceGen NIF has them
	std::vector<std::string> headTextures;
	for (auto& name : headShapeNames) {
		auto nifTextures = shapeTexFiles.find(name);
		if (!headFaceShapes_.count(name) || nifTextures == shapeTexFiles.end())
			continue;
		for (std::string path : nifTextures->second) {
			std::replace(path.begin(), path.end(), '\\', '/');
			std::string lower = path;
			std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			auto pos = lower.rfind("/textures/");
			if (pos != std::string::npos)
				path = path.substr(pos + 10);
			std::replace(path.begin(), path.end(), '/', '\\');
			if (!path.empty() && std::find(headTextures.begin(), headTextures.end(), path) == headTextures.end())
				headTextures.push_back(path);
		}
	}

	const lldata::NPCEntry npcCopy = *npc;
	NpcSkinDialog dialog(this,
						 data,
						 npcCopy,
						 info,
						 current,
						 modelSpace,
						 headTextures,
						 DataPath(),
						 Config["AppDir"] + "/PluginBackups",
						 [this, npcCopy](const NpcSkinDialog::Textures* preview, const NpcSkinDialog::HeadTextures* head) {
							 if (preview)
								 skinPreview_ = *preview;
							 else
								 skinPreview_.reset();
							 headPreview_ = head ? *head : NpcSkinDialog::HeadTextures();
							 if (const lldata::NPCEntry* shown = data.FindNpc(npcCopy.Key()))
								 SelectNpc(*shown, /*showOutfit*/ false);
						 });
	const bool saved = dialog.ShowModal() == wxID_OK;
	skinPreview_.reset();
	headPreview_.clear();
	if (!saved)
		return;
	if (const lldata::NPCEntry* shown = data.FindNpc(npcCopy.Key()))
		SelectNpc(*shown, /*showOutfit*/ false);
	SetStatusText(wxString::Format(_("Saved the textures of %s: %s in the output mod"), wxString::FromUTF8(npcCopy.displayName), wxString::FromUTF8(dialog.Saved())));
}

// ---------------------------------------------------------------------------
// .tri file loading helper
// ---------------------------------------------------------------------------

TriFile* LeveledListPreviewer::GetOrLoadTriFile(const std::string& nifRelativePath) {
	auto it = triFileCache_.find(nifRelativePath);
	if (it != triFileCache_.end())
		return &it->second;

	// Derive .tri path from the NIF path: strip _0/_1 weight suffix, replace .nif with .tri
	std::string triRelPath = nifRelativePath;
	if (triRelPath.size() > 6) {
		std::string ending = triRelPath.substr(triRelPath.size() - 6);
		std::transform(ending.begin(), ending.end(), ending.begin(), ::tolower);
		if (ending == "_0.nif" || ending == "_1.nif") {
			triRelPath = triRelPath.substr(0, triRelPath.size() - 6) + ".tri";
		}
		else if (triRelPath.size() > 4) {
			std::string ext = triRelPath.substr(triRelPath.size() - 4);
			std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
			if (ext == ".nif")
				triRelPath = triRelPath.substr(0, triRelPath.size() - 4) + ".tri";
		}
	}
	else if (triRelPath.size() > 4) {
		std::string ext = triRelPath.substr(triRelPath.size() - 4);
		std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
		if (ext == ".nif")
			triRelPath = triRelPath.substr(0, triRelPath.size() - 4) + ".tri";
	}

	std::string baseGamePath = Config["GameDataPath"];
	if (!baseGamePath.empty() && baseGamePath.back() != '/' && baseGamePath.back() != '\\')
		baseGamePath += '/';

	// Try loose file (with case-insensitive fallback)
	std::string fullTriPath = baseGamePath + triRelPath;
	TriFile tri;
	bool loaded = false;

	if (wxFileName::FileExists(fullTriPath)) {
		loaded = tri.Read(fullTriPath);
	}
	if (!loaded) {
		std::string resolved = lldata::LeveledListData::ResolveCaseInsensitive(baseGamePath, triRelPath);
		if (!resolved.empty())
			loaded = tri.Read(resolved);
	}

	if (!loaded)
		return nullptr;

	wxLogMessage("LeveledListPreviewer: Loaded .tri file for '%s' (%u shapes)", nifRelativePath, tri.GetShapeCount(MORPHTYPE_POSITION));
	auto [insIt, ok] = triFileCache_.emplace(nifRelativePath, std::move(tri));
	return &insIt->second;
}

// ---------------------------------------------------------------------------
// Body mesh loading (base layer: body, hands, feet)
// ---------------------------------------------------------------------------

bool LeveledListPreviewer::LoadNifFromPath(const std::string& relativePath, const std::string& prefix, int sourceSlot) {
	std::string baseGamePath = Config["GameDataPath"];
	if (!baseGamePath.empty() && baseGamePath.back() != '/' && baseGamePath.back() != '\\')
		baseGamePath += '/';

	NifFile nif;
	bool loaded = false;

	// Try loose file (with case-insensitive fallback)
	std::string fullPath = baseGamePath + relativePath;
	if (wxFileName::FileExists(fullPath)) {
		loaded = (nif.Load(fullPath) == 0);
	}
	if (!loaded) {
		std::string resolved = lldata::LeveledListData::ResolveCaseInsensitive(baseGamePath, relativePath);
		if (!resolved.empty())
			loaded = (nif.Load(resolved) == 0);
	}

	// Try BSA/BA2
	if (!loaded) {
		for (FSArchiveFile* archive : FSManager::archiveList()) {
			if (archive && archive->hasFile(relativePath)) {
				wxMemoryBuffer outData;
				archive->fileContents(relativePath, outData);
				if (!outData.IsEmpty()) {
					std::string content(static_cast<char*>(outData.GetData()), outData.GetDataLen());
					std::istringstream stream(content, std::istringstream::binary);
					loaded = (nif.Load(stream) == 0);
					break;
				}
			}
		}
	}

	if (!loaded)
		return false;

	std::vector<std::pair<NiShape*, Mesh*>> modelMeshes;
	for (auto& shapeName : nif.GetShapeNames()) {
		// Head geometry comes from the NPC's FaceGen NIF only. A shape named
		// after an HDPT record is head-part geometry and is not loaded from here.
		if (data.IsHeadPartEditorId(shapeName)) {
			wxLogMessage("  Ignoring head part shape '%s' in '%s' (head is provided by FaceGen NIF)", shapeName, relativePath);
			continue;
		}

		// Use prefix to avoid name collisions with outfit shapes
		std::string displayName = prefix.empty() ? shapeName : (prefix + shapeName);
		Mesh* m = gls.AddMeshFromNif(&nif, shapeName, displayName, nullptr, false);
		if (!m)
			continue;
		lighting_.SetShapeFlags(m->shapeName, GameLighting::ReadShapeFlags(nif, nif.FindBlockByName<NiShape>(shapeName)));

		const std::vector<Color4>* vcolors = nif.GetColorsForShape(shapeName);
		if (vcolors) {
			for (size_t v = 0; v < vcolors->size(); v++) {
				m->vcolors[v].x = vcolors->at(v).r;
				m->vcolors[v].y = vcolors->at(v).g;
				m->vcolors[v].z = vcolors->at(v).b;
				m->valpha[v] = vcolors->at(v).a;
			}
		}

		m->CreateBuffers();
		AddNifShapeTextures(&nif, shapeName, nullptr, m->shapeName);
		if (std::find(bodyShapeNames.begin(), bodyShapeNames.end(), m->shapeName) == bodyShapeNames.end())
			bodyShapeNames.push_back(m->shapeName);
		shapeNifSource[m->shapeName] = relativePath;
		if (sourceSlot != 0)
			bodyShapeSourceSlot[m->shapeName] = sourceSlot;

		// Extract partition body part IDs from NIF dismember skin
		auto* shape = nif.FindBlockByName<NiShape>(shapeName);
		if (shape) {
			modelMeshes.emplace_back(shape, m);
			ReadDismemberParts(nif, shape, m->shapeName);

			NiVector<BSDismemberSkinInstance::PartitionInfo> partInfo;
			std::vector<int> triParts;
			if (nif.GetShapePartitions(shape, partInfo, triParts)) {
				std::set<uint16_t> partIds;
				for (size_t i = 0; i < partInfo.size(); ++i)
					partIds.insert(partInfo[i].partID);
				bodyShapePartMap[m->shapeName] = std::move(partIds);
				wxLogMessage("  Body shape '%s' partition IDs: %zu entries", m->shapeName, bodyShapePartMap[m->shapeName].size());
			}

			// Record whether the shape's BSLightingShaderProperty has Skin Tint
			// enabled. The game engine forces the NPC's skin textures (NAM1 / NAM0) + QNAM
			// tint onto skin-tinted shapes regardless of dismember partition or
			// alt-tex entries; non-skin-tinted shapes keep their NIF-embedded
			// BSShaderTextureSet untouched.
			NiShader* shader = nif.GetShader(shape);
			bool skinTinted = shader && shader->IsSkinTinted();
			shapeIsSkinTinted[m->shapeName] = skinTinted;
			bodyShapeModelSpace_[m->shapeName] = shader && shader->IsModelSpace();
			if (auto* bslsp = dynamic_cast<BSLightingShaderProperty*>(shader)) {
				wxLogMessage("  Body shape '%s' skinTinted=%d bslspShaderType=%u SF1=0x%08X SF2=0x%08X tint=(%.3f,%.3f,%.3f) clamp=%u alpha=%.3f",
							 m->shapeName,
							 skinTinted ? 1 : 0,
							 shader->bslspShaderType,
							 bslsp->shaderFlags1,
							 bslsp->shaderFlags2,
							 bslsp->skinTintColor.x,
							 bslsp->skinTintColor.y,
							 bslsp->skinTintColor.z,
							 bslsp->textureClampMode,
							 bslsp->alpha);
			}
			else {
				wxLogMessage("  Body shape '%s' skinTinted=%d (no BSLightingShaderProperty)", m->shapeName, skinTinted ? 1 : 0);
			}
		}
	}

	// The race's skin is worn wherever no shown outfit shape covers its slots.
	std::vector<std::string> modelMeshNames;
	for (auto& entry : modelMeshes)
		modelMeshNames.push_back(entry.second->shapeName);
	actorAnim_.RegisterModel(nif, relativePath, ActorAnimation::ModelKind::Armor, modelMeshes, [this, modelMeshNames]() {
		for (auto& name : modelMeshNames) {
			auto it = raceBodyShapeCovered_.find(name);
			if (it == raceBodyShapeCovered_.end() || !it->second)
				return true;
		}
		return false;
	});

	return true;
}

void LeveledListPreviewer::LoadBodyMeshes() {
	// Selectively clear race-body shape info while preserving entries belonging
	// to head shapes AND outfit shapes. ReconcileBodyAndOutfitShapes relies on
	// bodyShapePartMap entries for outfit shapes (populated during outfit load)
	// to know which slots an outfit covers and to retarget race textures onto
	// the outfit's reference body shape — wiping them here breaks the deferred
	// reload path on initial load.
	{
		std::set<std::string> raceBodySet(bodyShapeNames.begin(), bodyShapeNames.end());

		for (auto it = bodyGameVerts.begin(); it != bodyGameVerts.end();) {
			if (raceBodySet.count(it->first))
				it = bodyGameVerts.erase(it);
			else
				++it;
		}
		for (auto it = bodyShapePartMap.begin(); it != bodyShapePartMap.end();) {
			if (raceBodySet.count(it->first))
				it = bodyShapePartMap.erase(it);
			else
				++it;
		}
		for (auto it = shapeIsSkinTinted.begin(); it != shapeIsSkinTinted.end();) {
			if (raceBodySet.count(it->first))
				it = shapeIsSkinTinted.erase(it);
			else
				++it;
		}
		for (auto it = bodyShapeSourceSlot.begin(); it != bodyShapeSourceSlot.end();) {
			if (raceBodySet.count(it->first))
				it = bodyShapeSourceSlot.erase(it);
			else
				++it;
		}
	}

	// Determine which body NIF paths to load.
	//
	// Game-accurate skin resolution chain when an NPC is selected:
	//   NIFs:     NPC's WNAM (skin ARMO) → race's WNAM ARMO. No vanilla fallback;
	//             a slot the chain cannot resolve is an error (status bar + log).
	//   Textures: NPC's WNAM TXST → race's WNAM TXST → NIF's embedded BSShaderTextureSet
	//             (i.e. the textures shipped with the chosen skin NIF).
	//
	// Only load body parts whose slots are NOT already provided by the outfit.
	// If the outfit declares e.g. slot 32, it supplies its own body mesh and we
	// must not load the default/WNAM body underneath it.
	const std::string suffix = useHighWeight ? "_1.nif" : "_0.nif";

	struct SlotNif {
		int slot;
		std::string path;
	};
	std::vector<SlotNif> bodyNifs;

	if (!currentHeadNpc.first.empty()) {
		const std::string npcText = lldata::NpcKeyText(currentHeadNpc);
		auto paths = data.ResolveNpcBodyNifPaths(currentHeadNpc, useHighWeight);
		wxLogMessage("LeveledListPreviewer: ResolveNpcBodyNifPaths('%s') -> body='%s' hands='%s' feet='%s'", npcText, paths.body, paths.hands, paths.feet);

		if (!paths.body.empty())
			bodyNifs.push_back({32, paths.body});
		if (!paths.hands.empty())
			bodyNifs.push_back({33, paths.hands});
		if (!paths.feet.empty())
			bodyNifs.push_back({37, paths.feet});

		// Report any slots the NPC/race chain failed to provide (and that the outfit
		// doesn't already cover). No vanilla femalebody fallback under an NPC.
		std::vector<std::string> missing;
		if (paths.body.empty() && !outfitDeclaredSlots.count(32))
			missing.emplace_back("body");
		if (paths.hands.empty() && !outfitDeclaredSlots.count(33))
			missing.emplace_back("hands");
		if (paths.feet.empty() && !outfitDeclaredSlots.count(37))
			missing.emplace_back("feet");

		if (!missing.empty()) {
			std::string slotList;
			for (size_t i = 0; i < missing.size(); ++i) {
				if (i)
					slotList += ", ";
				slotList += missing[i];
			}
			std::string err = "NPC '" + npcText + "': no skin NIF defined for " + slotList + " (neither NPC's WNAM nor race's WNAM resolves)";
			wxLogError("LeveledListPreviewer: %s", err.c_str());
			SetStatusText(wxString::FromUTF8(err));
		}
		else if (!bodyNifs.empty()) {
			wxLogMessage("LeveledListPreviewer: Using NPC '%s' body meshes (NPC->race chain)", npcText);
		}
	}
	else {
		// No NPC selected — fall back to vanilla femalebody so the outfit can be
		// previewed standalone. This is the only path that may use defaults.
		bodyNifs.push_back({32, "meshes/actors/character/character assets/femalebody" + suffix});
		bodyNifs.push_back({33, "meshes/actors/character/character assets/femalehands" + suffix});
		bodyNifs.push_back({37, "meshes/actors/character/character assets/femalefeet" + suffix});
	}

	for (auto& entry : bodyNifs) {
		if (!LoadNifFromPath(entry.path, "", entry.slot)) {
			wxLogMessage("LeveledListPreviewer: Body part not found: %s", entry.path);
			continue;
		}
		// Visibility of race body shapes is decided later in
		// ReconcileBodyAndOutfitShapes(), which inspects the dismember
		// partitions of the actually-loaded outfit shapes. We must not
		// pre-hide based solely on outfitDeclaredSlots (the union of ARMO
		// BOD2 flags), because an ARMO may declare e.g. slot 33 (Hands)
		// without its NIF actually containing a hands shape — pre-hiding
		// would leave the body without any hands geometry.
	}

	if (bodyShapeNames.empty())
		return;

	// When NPC is selected but neither the NPC's WNAM nor the race's WNAM defined
	// any TXST overrides, fall through and let the loaded NIF's embedded
	// BSShaderTextureSet (the model author's chosen textures) remain in effect.
	// That IS the in-game behavior and the user-requested fallback — log it so
	// the chain is traceable.
	if (!currentHeadNpc.first.empty() && !hasNpcSkinTextures) {
		wxLogMessage("LeveledListPreviewer: NPC '%s' has no WNAM/race TXST override - using NIF embedded textures", lldata::NpcKeyText(currentHeadNpc));
	}

	// Apply per-slot NPC skin textures (body / hands / feet independently) and
	// the NPC's QNAM tint. Skin textures come from the NPC's WNAM ARMO or (fallback)
	// the race's default skin ARMO, with ARMAs filtered by RNAM to the NPC's race.
	if (hasNpcSkinTextures || hasNpcTint) {
		std::string baseGamePath = Config["GameDataPath"];
		if (!baseGamePath.empty() && baseGamePath.back() != '/' && baseGamePath.back() != '\\')
			baseGamePath += '/';

		auto resolveTexFiles = [&](const std::array<std::string, 8>& src) -> std::vector<std::string> {
			const uint8_t MAX_TEX = 10;
			std::vector<std::string> tf(MAX_TEX);
			for (int i = 0; i < 8; ++i) {
				if (src[i].empty())
					continue;
				const int slot = kNifSlotOfTxst[i];
				std::string path = src[i];
				std::replace(path.begin(), path.end(), '\\', '/');
				if (path.find("textures/") == std::string::npos)
					path = "textures/" + path;
				std::string fullPath = baseGamePath + path;
				if (wxFileName::FileExists(fullPath)) {
					tf[slot] = fullPath;
				}
				else {
					std::string resolved = lldata::LeveledListData::ResolveCaseInsensitive(baseGamePath, path);
					tf[slot] = resolved.empty() ? fullPath : resolved;
				}
			}
			return tf;
		};

		std::vector<std::string> bodyTex = hasNpcSkinTextures ? resolveTexFiles(npcBodyPartTextures.body) : std::vector<std::string>{};
		std::vector<std::string> handsTex = hasNpcSkinTextures ? resolveTexFiles(npcBodyPartTextures.hands) : std::vector<std::string>{};
		std::vector<std::string> feetTex = hasNpcSkinTextures ? resolveTexFiles(npcBodyPartTextures.feet) : std::vector<std::string>{};

		std::string vShader = Config["AppDir"] + "/res/shaders/game_lighting.vert";
		std::string fShader = Config["AppDir"] + "/res/shaders/game_lighting.frag";
		TargetGame targetGame = (TargetGame)Config.GetIntValue("TargetGame");
		if (targetGame == FO4 || targetGame == FO4VR || targetGame == FO76) {
			vShader = Config["AppDir"] + "/res/shaders/fo4_default.vert";
			fShader = Config["AppDir"] + "/res/shaders/fo4_default.frag";
		}

		auto applyToShape = [&](const std::string& name, const std::vector<std::string>& texFiles, const char* slotLabel) {
			Mesh* m = gls.GetMesh(name);
			if (!m)
				return;

			// Material override (if we resolved textures for this slot)
			if (!texFiles.empty() && !texFiles[0].empty()) {
				GLMaterial* glMat = gls.AddMaterial(texFiles, vShader, fShader);
				if (glMat) {
					m->material = glMat;
					shapeMaterials[name] = glMat;
					gls.UpdateShaders(m);
					wxLogMessage("LeveledListPreviewer: Applied NPC %s skin texture to '%s': %s (subsurface '%s')", slotLabel, name, texFiles[0], texFiles[2]);
				}
			}

			// QNAM tint via the mesh-level subColor uniform (shader does vColor.rgb *= subColor).
			// Unlike vertex colors this doesn't require the NIF's vertex-color flag, so it works
			// on the vanilla femalebody.nif.
			if (hasNpcTint)
				m->color = nifly::Vector3(npcTintR, npcTintG, npcTintB);
		};

		// Game-accurate skin retexture: the engine forces the NPC's skin TXST
		// (NAM1 / NAM0, and QNAM tint) onto shapes whose BSLightingShaderProperty
		// has Skin Tint enabled (bslspShaderType == BSLSP_SKINTINT). All other
		// shapes — including secondary anatomy shapes (3BA vagina/anus) that
		// share partition 32 with the body but carry their own non-skin-tint
		// shader — keep their NIF-embedded BSShaderTextureSet untouched and
		// do not receive the QNAM tint.
		//
		// Slot routing (body vs hands vs feet TXST) is by which body NIF the
		// shape was loaded from (recorded in bodyShapeSourceSlot at load time).
		for (auto& name : bodyShapeNames) {
			auto stIt = shapeIsSkinTinted.find(name);
			if (stIt == shapeIsSkinTinted.end() || !stIt->second) {
				wxLogMessage("LeveledListPreviewer: Preserving NIF-embedded textures for non-skin-tinted body shape '%s'", name);
				continue;
			}
			auto slotIt = bodyShapeSourceSlot.find(name);
			if (slotIt == bodyShapeSourceSlot.end())
				continue;
			switch (slotIt->second) {
				case 32: applyToShape(name, bodyTex, "body"); break;
				case 33: applyToShape(name, handsTex, "hands"); break;
				case 37: applyToShape(name, feetTex, "feet"); break;
			}
		}
	}

	// Cache game body verts for reset to "(none)".
	for (auto& name : bodyShapeNames) {
		Mesh* m = gls.GetMesh(name);
		if (!m || m->nVerts <= 0)
			continue;
		std::vector<Vector3> verts(m->nVerts);
		for (int i = 0; i < m->nVerts; i++)
			verts[i] = Mesh::TransformPosMeshToNif(m->verts[i]);
		bodyGameVerts[name] = std::move(verts);

		// Pre-load .tri file for this body NIF
		auto srcIt = shapeNifSource.find(name);
		if (srcIt != shapeNifSource.end())
			GetOrLoadTriFile(srcIt->second);
	}

	// Apply current preset if one was chosen
	if (!currentPresetName.empty() && currentPresetName != "(none)")
		ApplyPresetToBody(currentPresetName, true);
}

// Reconcile after outfit pieces are loaded:
// 1. Hide race-loaded body parts whose dismember slot is already represented by
//    an outfit shape (e.g. a cloak NIF that bundles its own hands shape — the
//    cloak ARMO declares slot 14, not 33, so we cannot tell ahead of time, and
//    end up rendering both ChildHands AND the cloak's bundled Hands).
// 2. Apply the resolved NPC/race skin TXST onto outfit shapes that occupy a
//    body slot, so the outfit's "Hands"/"Body"/"Feet" use the NPC's skin tone
//    rather than whatever the model author baked into the NIF.
void LeveledListPreviewer::ReconcileBodyAndOutfitShapes() {
	if (outfitShapeNames.empty())
		return;

	// Set of dismember slot IDs that any outfit shape occupies. Used below
	// only for choosing which race-shape textures to copy onto outfit body
	// shapes (the visibility hide decision now lives in
	// ApplyRaceBodyPartVisibility, which keys off currently-shown outfit
	// shapes so per-shape overlay toggles can re-reveal hidden body parts).
	std::set<uint16_t> outfitCoveredSlots;
	std::set<std::string> outfitShapeSet(outfitShapeNames.begin(), outfitShapeNames.end());
	for (auto& [name, partIds] : bodyShapePartMap) {
		if (!outfitShapeSet.count(name))
			continue;
		for (uint16_t p : partIds) {
			if (p == 32 || p == 33 || p == 37)
				outfitCoveredSlots.insert(p);
		}
	}

	// Also treat slots declared by the outfit ARMOs' BOD2 as covered, even when
	// the bundled NIF shapes carry different partitions (common for high heels
	// and gauntlets that paint themselves with partition 32 but whose ARMA BOD2
	// explicitly claims slot 37 / 33). This matches game behaviour: the engine
	// uses the ARMA slot mask to suppress race body shapes, not the NIF
	// partitions. Example: Vin Valkyrie boots NIF shapes are tagged [32], but
	// the ARMA declares slot 37 — without this union the race Feet shape would
	// clip through the boots.
	for (int slot : {32, 33, 37}) {
		if (outfitDeclaredSlots.count(slot))
			outfitCoveredSlots.insert(static_cast<uint16_t>(slot));
	}

	if (!outfitCoveredSlots.empty()) {
		std::string covered;
		for (uint16_t p : outfitCoveredSlots) {
			if (!covered.empty())
				covered += ",";
			covered += std::to_string(p);
		}
		wxLogMessage("ReconcileBodyAndOutfitShapes: outfit covers body slots [%s]", covered);
	}

	// Drive race body / hair visibility from the set of currently visible
	// outfit shapes (mirrors the user's overlay state instead of the outfit's
	// declared slot union).
	ApplyRaceBodyPartVisibility();

	// Apply NPC/race skin TXST (or, when no ESP TXST was found, the textures
	// captured from the race body NIF's BSShaderTextureSet) to outfit body
	// shapes. Note: we do NOT early-exit on `!hasNpcSkinTextures && !hasNpcTint`
	// — the NIF-fallback path further down still needs to run so the outfit's
	// reference body shape picks up the right race texture even when no NPC
	// has been re-selected since the previewer launched (initial load with a
	// previously persisted outfit, in particular).
	std::string baseGamePath = Config["GameDataPath"];
	if (!baseGamePath.empty() && baseGamePath.back() != '/' && baseGamePath.back() != '\\')
		baseGamePath += '/';

	auto resolveTexFiles = [&](const std::array<std::string, 8>& src) -> std::vector<std::string> {
		const uint8_t MAX_TEX = 10;
		std::vector<std::string> tf(MAX_TEX);
		for (int i = 0; i < 8; ++i) {
			if (src[i].empty())
				continue;
			const int slot = kNifSlotOfTxst[i];
			std::string path = src[i];
			std::replace(path.begin(), path.end(), '\\', '/');
			if (path.find("textures/") == std::string::npos)
				path = "textures/" + path;
			std::string fullPath = baseGamePath + path;
			if (wxFileName::FileExists(fullPath)) {
				tf[slot] = fullPath;
			}
			else {
				std::string resolved = lldata::LeveledListData::ResolveCaseInsensitive(baseGamePath, path);
				tf[slot] = resolved.empty() ? fullPath : resolved;
			}
		}
		return tf;
	};

	std::vector<std::string> bodyTex = hasNpcSkinTextures ? resolveTexFiles(npcBodyPartTextures.body) : std::vector<std::string>{};
	std::vector<std::string> handsTex = hasNpcSkinTextures ? resolveTexFiles(npcBodyPartTextures.hands) : std::vector<std::string>{};
	std::vector<std::string> feetTex = hasNpcSkinTextures ? resolveTexFiles(npcBodyPartTextures.feet) : std::vector<std::string>{};

	std::string vShader = Config["AppDir"] + "/res/shaders/game_lighting.vert";
	std::string fShader = Config["AppDir"] + "/res/shaders/game_lighting.frag";
	TargetGame targetGame = (TargetGame)Config.GetIntValue("TargetGame");
	if (targetGame == FO4 || targetGame == FO4VR || targetGame == FO76) {
		vShader = Config["AppDir"] + "/res/shaders/fo4_default.vert";
		fShader = Config["AppDir"] + "/res/shaders/fo4_default.frag";
	}

	auto applyToShape = [&](const std::string& name, const std::vector<std::string>& texFiles, const char* slotLabel) {
		Mesh* m = gls.GetMesh(name);
		if (!m)
			return;
		if (!texFiles.empty() && !texFiles[0].empty()) {
			GLMaterial* glMat = gls.AddMaterial(texFiles, vShader, fShader);
			if (glMat) {
				m->material = glMat;
				shapeMaterials[name] = glMat;
				gls.UpdateShaders(m);
				wxLogMessage("ReconcileBodyAndOutfitShapes: Applied NPC %s skin texture to outfit shape '%s': %s (subsurface '%s')", slotLabel, name, texFiles[0], texFiles[2]);
			}
		}
		if (hasNpcTint)
			m->color = nifly::Vector3(npcTintR, npcTintG, npcTintB);
	};

	// Lookup the resolved texture file paths captured from a race body shape's
	// BSShaderTextureSet during LoadNifFromPath/AddNifShapeTextures. We use this
	// as a fallback for outfit body shapes when the ESP texture chain (WNAM
	// ARMA → MO3S → TXST) didn't produce any textures: the race NIF's embedded
	// texture references are the next source of truth (game behavior).
	auto raceShapeTexFor = [&](uint16_t slot) -> const std::vector<std::string>* {
		for (auto& raceShape : bodyShapeNames) {
			auto pit = bodyShapePartMap.find(raceShape);
			if (pit == bodyShapePartMap.end() || !pit->second.count(slot))
				continue;
			auto tit = shapeTexFiles.find(raceShape);
			if (tit != shapeTexFiles.end() && !tit->second.empty() && !tit->second[0].empty())
				return &tit->second;
		}
		return nullptr;
	};

	// Game-accurate retexture for outfit shapes: only shapes whose
	// BSLightingShaderProperty has Skin Tint enabled receive the NPC's
	// skin TXST + QNAM tint. Slot routing is by dismember partition (32/33/37).
	// Non-skin-tinted outfit shapes keep their NIF-embedded BSShaderTextureSet,
	// which is what the engine does too.
	for (auto& outfitShape : outfitShapeNames) {
		auto stIt = shapeIsSkinTinted.find(outfitShape);
		if (stIt == shapeIsSkinTinted.end() || !stIt->second)
			continue;
		auto it = bodyShapePartMap.find(outfitShape);
		if (it == bodyShapePartMap.end())
			continue;

		uint16_t slot = 0;
		const std::vector<std::string>* tex = nullptr;
		const char* slotLabel = nullptr;
		if (it->second.count(32)) {
			slot = 32;
			slotLabel = "body";
			if (!bodyTex.empty() && !bodyTex[0].empty())
				tex = &bodyTex;
		}
		else if (it->second.count(33)) {
			slot = 33;
			slotLabel = "hands";
			if (!handsTex.empty() && !handsTex[0].empty())
				tex = &handsTex;
		}
		else if (it->second.count(37)) {
			slot = 37;
			slotLabel = "feet";
			if (!feetTex.empty() && !feetTex[0].empty())
				tex = &feetTex;
		}
		if (slot == 0)
			continue;

		// Fall back to the race body NIF's embedded texture set when no
		// ESP-defined TXST was found for this slot.
		if (!tex)
			tex = raceShapeTexFor(slot);
		if (tex)
			applyToShape(outfitShape, *tex, slotLabel);
	}
}

// ---------------------------------------------------------------------------
// NPC head mesh loading
// ---------------------------------------------------------------------------

void LeveledListPreviewer::ClearHeadMeshes() {
	if (canvas && context)
		canvas->SetCurrent(*context);
	for (auto& name : headShapeNames) {
		gls.DeleteMesh(name);
		shapeNifSource.erase(name);
		bodyShapePartMap.erase(name);
		dismemberParts_.erase(name);
		shapeMaterials.erase(name);
		headGameVerts.erase(name);
		headShapeNifName_.erase(name);
	}
	headShapeNames.clear();
	headFaceShapes_.clear();
	headHairShapes_.clear();
	hairShapeCovered_.clear();
}

void LeveledListPreviewer::ApplyHeadTexturePreview(const std::string& meshName) {
	if (headPreview_.empty())
		return;
	Mesh* m = gls.GetMesh(meshName);
	auto textures = shapeTexFiles.find(meshName);
	if (!m || textures == shapeTexFiles.end())
		return;
	const std::string dataPath = DataPath();
	std::vector<std::string> texFiles = textures->second;
	bool changed = false;
	for (auto& file : texFiles) {
		// The texture as a TXST stores it: below the textures folder, backslashes, lower case
		std::string key = file;
		std::replace(key.begin(), key.end(), '/', '\\');
		std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		auto pos = key.rfind("\\textures\\");
		key = pos != std::string::npos ? key.substr(pos + 10) : key;
		auto replacement = headPreview_.find(key);
		if (replacement == headPreview_.end())
			continue;
		std::string relative = "textures/" + replacement->second;
		std::replace(relative.begin(), relative.end(), '\\', '/');
		std::string resolved = lldata::LeveledListData::ResolveCaseInsensitive(dataPath, relative);
		file = resolved.empty() ? dataPath + relative : resolved;
		changed = true;
	}
	if (!changed)
		return;
	GLMaterial* glMat = gls.AddMaterial(texFiles, Config["AppDir"] + "/res/shaders/game_lighting.vert", Config["AppDir"] + "/res/shaders/game_lighting.frag");
	if (!glMat)
		return;
	m->material = glMat;
	shapeMaterials[meshName] = glMat;
	gls.UpdateShaders(m);
	wxLogMessage("LeveledListPreviewer: Previewing head textures on '%s'", meshName);
}

void LeveledListPreviewer::LoadHeadMesh(const lldata::NPCEntry& npc) {
	ClearHeadMeshes();

	// Ensure skeleton is loaded for bone transforms
	std::string skelPath = FindSkeletonNifPath();
	if (!skelPath.empty()) {
		// Initialize skeleton root name if not set
		if (Config["Anim/SkeletonRootName"].empty()) {
			Config.SetValue("Anim/SkeletonRootName", "NPC Root [Root]");
		}
		AnimSkeleton::getInstance().LoadFromNif(skelPath);
	}

	// FaceGen NIF path: meshes/actors/character/FaceGenData/FaceGeom/{plugin}/{formid:08X}.nif
	// The top byte of a FormID is the plugin's load-order index and is NOT part of
	// the on-disk name — FaceGen files (especially in BSAs) use the FormID with top
	// byte == 0x00 regardless of where the plugin sits in load order. Strip it.
	char formIdBuf[16];
	std::snprintf(formIdBuf, sizeof(formIdBuf), "%08X", npc.formId & 0x00FFFFFFu);
	std::string relativePath = "meshes/actors/character/FaceGenData/FaceGeom/" + npc.plugin + "/" + formIdBuf + ".nif";

	// The FaceGen NIF of the defining plugin, else of the latest override plugin
	// that has one: loose (the output mod's, then the Data folder's) or in an
	// archive (vanilla DLC FaceGen NIFs only ship inside the DLC BSAs).
	NifFile nif;
	const std::string loadedPath = data.FindFaceGenNif(npc);
	std::vector<char> nifData;
	if (loadedPath.empty() || !data.ReadGameFile(loadedPath, nifData)) {
		wxLogWarning("LeveledListPreviewer: FaceGen NIF not found (native path + %zu overrides): %s", npc.overrides.size(), relativePath);
		return;
	}
	{
		std::istringstream stream(std::string(nifData.begin(), nifData.end()), std::istringstream::binary);
		if (nif.Load(stream) != 0) {
			wxLogError("LeveledListPreviewer: Failed to load the FaceGen NIF %s", loadedPath);
			return;
		}
	}
	if (loadedPath != relativePath)
		wxLogMessage("LeveledListPreviewer: FaceGen via override: %s", loadedPath);

	// Position correction for head shapes. We're not running a skinning shader,
	// so AddMeshFromNif positions each shape using its stored xformSkinToGlobal,
	// which is inconsistent across shapes within a FaceGen NIF: the face shape
	// has verts pre-baked at head height with skinToGlobal=identity, while the
	// mouth/teeth shape has verts at bone-local origin with skinToGlobal=identity
	// too — the latter renders on the ground.
	//
	// The correct per-vertex position in world space is:
	//     final = char_headBone_global * xformSkinToBone * vert_nif
	// which in mesh-space coordinates is:
	//     xformMeshToModel = xformNifToMesh * char_head_global * xformSkinToBone * xformMeshToNif
	//
	// This replaces AddMeshFromNif's positioning entirely. It uses xformSkinToBone
	// from each shape's own skin data, so the face's translation(0,0,-120) maps
	// face verts to bone-local origin and then char_head_global lifts them back to
	// head height (net identity), while the mouth's identity skin-to-bone leaves
	// verts at origin and char_head_global translates them to the head.
	nifly::MatTransform charHeadBoneGlobal;
	bool haveCharHeadBone = AnimSkeleton::getInstance().GetBoneTransformToGlobal("NPC Head [Head]", charHeadBoneGlobal)
							|| AnimSkeleton::getInstance().GetBoneTransformToGlobal("NPC Head", charHeadBoneGlobal);
	if (!haveCharHeadBone) {
		wxLogError("LeveledListPreviewer: NPC Head bone not in skeleton; head shape positioning will be incorrect");
	}

	auto applyHeadCorrection = [&](Mesh* m, NifFile& sourceNif, const std::string& shapeName) {
		if (!m || !haveCharHeadBone)
			return;
		auto* shape = sourceNif.FindBlockByName<NiShape>(shapeName);
		if (!shape || !shape->IsSkinned())
			return;

		nifly::MatTransform skinToBone;
		if (!sourceNif.GetShapeTransformSkinToBone(shape, "NPC Head [Head]", skinToBone))
			if (!sourceNif.GetShapeTransformSkinToBone(shape, "NPC Head", skinToBone))
				return; // shape isn't weighted to NPC Head — leave AddMeshFromNif's positioning

		nifly::MatTransform targetNif = charHeadBoneGlobal.ComposeTransforms(skinToBone);
		nifly::MatTransform targetMesh = Mesh::xformNifToMesh.ComposeTransforms(targetNif.ComposeTransforms(Mesh::xformMeshToNif));
		m->SetXformMeshToModel(targetMesh);
		wxLogMessage("LeveledListPreviewer: head correction for '%s': skinToBone=(%.2f,%.2f,%.2f) charHead=(%.2f,%.2f,%.2f)",
					 shapeName,
					 skinToBone.translation.x,
					 skinToBone.translation.y,
					 skinToBone.translation.z,
					 charHeadBoneGlobal.translation.x,
					 charHeadBoneGlobal.translation.y,
					 charHeadBoneGlobal.translation.z);
	};

	std::vector<std::pair<NiShape*, Mesh*>> modelMeshes;
	for (auto& shapeName : nif.GetShapeNames()) {
		std::string meshName = "_head_" + shapeName;
		Mesh* m = gls.AddMeshFromNif(&nif, shapeName, meshName, nullptr, false);
		if (!m)
			continue;
		lighting_.SetShapeFlags(m->shapeName, GameLighting::ReadShapeFlags(nif, nif.FindBlockByName<NiShape>(shapeName)));

		applyHeadCorrection(m, nif, shapeName);

		// Targeted opacity fix: only for the face shape. Hair, eyelashes and brows RELY on
		// per-vertex alpha + alpha-blending to fade their edges; zeroing those flags turns
		// them into solid planes (the "artifact" the user saw).
		//
		// The invisible-face bug is specific to FaceGen NIFs where the face shape has
		// vertexAlpha=true but the vertex data includes zero-alpha verts (used in-engine as
		// a tint-layer blend mask, not opacity). Our shader treats that alpha as opacity and
		// discards via alphaThreshold → invisible face.
		//
		// Heuristic for "this is the face shape": name contains "head", "face" or "basehead"
		// (nifly shape naming convention for FaceGen), case-insensitive.
		auto toLower = [](std::string s) {
			for (auto& c : s)
				c = std::tolower(static_cast<unsigned char>(c));
			return s;
		};
		std::string lowerShape = toLower(shapeName);
		bool isFaceShape = lowerShape.find("head") != std::string::npos || lowerShape.find("face") != std::string::npos || lowerShape.find("basehead") != std::string::npos;

		if (isFaceShape) {
			// Force valpha buffer to 1.0 and disable the shape's vertex-alpha flag so the
			// vertex shader's default vColor.a = 1.0 wins. Leaves alphaFlags untouched so
			// other shape flags (e.g. model-space normals) stay correct.
			if (m->valpha) {
				for (int v = 0; v < m->nVerts; v++)
					m->valpha[v] = 1.0f;
			}
			m->vertexAlpha = false;
		}

		wxLogMessage("LoadHeadMesh: shape='%s' face=%s nVerts=%d vcolorFlag=%s valphaFlag=%s alphaFlags=%u alphaThr=%u",
					 shapeName,
					 isFaceShape ? "yes" : "no",
					 m->nVerts,
					 m->vertexColors ? "on" : "off",
					 m->vertexAlpha ? "on" : "off",
					 (unsigned)m->alphaFlags,
					 (unsigned)m->alphaThreshold);

		// QNAM tint via mesh subColor uniform (shader: vColor.rgb *= subColor).
		if (hasNpcTint)
			m->color = nifly::Vector3(npcTintR, npcTintG, npcTintB);

		m->CreateBuffers();
		AddNifShapeTextures(&nif, shapeName, nullptr, meshName);
		if (NiShader* shader = nif.GetShader(nif.FindBlockByName<NiShape>(shapeName)); shader && shader->bslspShaderType == BSLSP_FACE) {
			headFaceShapes_.insert(meshName);
			ApplyHeadTexturePreview(meshName);
		}
		headShapeNames.push_back(meshName);
		shapeNifSource[meshName] = relativePath;
		headShapeNifName_[meshName] = shapeName;
		if (m->nVerts > 0) {
			std::vector<Vector3> gameVerts(m->nVerts);
			for (int i = 0; i < m->nVerts; i++)
				gameVerts[i] = Mesh::TransformPosMeshToNif(m->verts[i]);
			headGameVerts[meshName] = std::move(gameVerts);
		}
		GetOrLoadTriFile(relativePath);

		// Extract partition body part IDs from NIF dismember skin
		auto* shape = nif.FindBlockByName<NiShape>(shapeName);
		if (shape) {
			modelMeshes.emplace_back(shape, m);
			ReadDismemberParts(nif, shape, meshName);

			NiVector<BSDismemberSkinInstance::PartitionInfo> partInfo;
			std::vector<int> triParts;
			bool gotParts = nif.GetShapePartitions(shape, partInfo, triParts);

			// Fallback: if GetShapePartitions fails (e.g. no NiSkinPartition),
			// try to get slot info directly from BSDismemberSkinInstance if it exists.
			if (!gotParts || partInfo.empty()) {
				auto* bsdSkin = nif.GetHeader().GetBlock<BSDismemberSkinInstance>(shape->SkinInstanceRef());
				if (bsdSkin) {
					partInfo = bsdSkin->partitions;
					gotParts = true;
				}
			}

			if (gotParts && !partInfo.empty()) {
				std::set<uint16_t> partIds;
				for (size_t i = 0; i < partInfo.size(); ++i)
					partIds.insert(partInfo[i].partID);
				// Hairlines are not of the head part type Hair, but have a hair slot's partition.
				for (uint16_t hairPart : {31, 41, 131, 141}) {
					if (partIds.count(hairPart))
						headHairShapes_.insert(meshName);
				}
				bodyShapePartMap[meshName] = std::move(partIds);
			}
			if (data.IsHairHeadPart(shapeName))
				headHairShapes_.insert(meshName);
		}
	}
	actorAnim_.RegisterModel(nif, loadedPath, ActorAnimation::ModelKind::FaceGenHead, modelMeshes, nullptr);

	UpdateHeadVisibility();

	// Apply the active BodySlide preset to head morphs so the head's neck
	// vertices follow the body's morphed neck (closes the otherwise-visible
	// neck seam on the standard races).
	if (!currentPresetName.empty() && currentPresetName != "(none)")
		ApplyPresetToHead(currentPresetName, true);

	wxLogMessage("LeveledListPreviewer: Loaded head NIF for NPC '%s' (%s): %zu shapes", npc.editorId, formIdBuf, headShapeNames.size());
	gls.RenderOneFrame();
}

void LeveledListPreviewer::OnHeadEntered(wxCommandEvent& WXUNUSED(event)) {
	if (!headCtrl)
		return;

	std::string text = headCtrl->GetValue().ToStdString();
	if (text.empty()) {
		ClearHeadMeshes();
		ClearNpcWig();
		currentHeadNpc = {};
		skinPreview_.reset();
		UpdateBodyTexturesButton();
		LoadRememberedNpcWig();
		SelectWigListEntry();
		hasNpcSkinTextures = false;
		npcBodyPartTextures = {};
		hasNpcTint = false;
		npcTintR = npcTintG = npcTintB = 1.0f;
		// Reload default body meshes
		if (showBody) {
			if (canvas && context)
				canvas->SetCurrent(*context);
			for (auto& name : bodyShapeNames)
				gls.DeleteMesh(name);
			bodyShapeNames.clear();
			bodyGameVerts.clear();
			LoadBodyMeshes();
		}
		// Without an NPC there is no default outfit to show.
		ShowOutfitSelection();
		return;
	}

	// Check for exact match in display-name map
	auto it = npcByDisplay.find(text);
	if (it == npcByDisplay.end()) {
		// Try matching by editorId directly
		auto& npcs = data.GetNPCs();
		for (size_t i = 0; i < npcs.size(); ++i) {
			if (npcs[i].editorId == text) {
				it = npcByDisplay.find(npcs[i].displayName);
				break;
			}
		}
	}

	if (it == npcByDisplay.end()) {
		SetStatusText(wxString::Format(_("NPC not found: %s"), text));
		return;
	}

	auto& npc = data.GetNPCs()[it->second];
	SelectNpc(npc, /*showOutfit*/ true);
	// The NPCs box selects the NPC too (if it lists it).
	restoringSelection_ = true;
	RefreshNpcList();
	restoringSelection_ = false;
}

// ---------------------------------------------------------------------------
// SelectNpc — shared head + body + skin texture wiring for both modes
// ---------------------------------------------------------------------------

void LeveledListPreviewer::SelectNpc(const lldata::NPCEntry& npc, bool showOutfit) {
	currentHeadNpc = npc.Key();
	Config.SetValue("LLPreviewer/HeadNpc", lldata::NpcKeyText(currentHeadNpc));
	LoadHeadMesh(npc);

	// Show the display name (full in-game name) in the text box, not the editor ID.
	if (headCtrl && !npc.displayName.empty() && headCtrl->GetValue().ToStdString() != npc.displayName)
		headCtrl->ChangeValue(wxString::FromUTF8(npc.displayName));

	const std::string& logName = !npc.fullName.empty() ? npc.fullName : npc.editorId;

	// Resolve per-slot NPC skin textures (body / hands / feet independently).
	ResolveNpcSkinTextures();
	UpdateBodyTexturesButton();

	if (hasNpcSkinTextures) {
		std::string skinLog = "LeveledListPreviewer: NPC '" + logName + "' skin resolved — body='" + npcBodyPartTextures.body[0] + "' hands='" + npcBodyPartTextures.hands[0]
							  + "' feet='" + npcBodyPartTextures.feet[0] + "'";
		wxLogMessage("%s", skinLog.c_str());
	}
	else {
		wxLogMessage("LeveledListPreviewer: NPC '%s' no skin texture overrides resolved (will use NIF embedded textures)", logName.c_str());
	}

	// QNAM face tint (skin complexion).
	hasNpcTint = npc.hasTint;
	if (hasNpcTint) {
		npcTintR = npc.tintR / 255.0f;
		npcTintG = npc.tintG / 255.0f;
		npcTintB = npc.tintB / 255.0f;
		wxLogMessage("LeveledListPreviewer: NPC '%s' tint RGB=(%u,%u,%u)", logName.c_str(), npc.tintR, npc.tintG, npc.tintB);
	}

	// Always reload body meshes when NPC changes — the body mesh paths themselves
	// may differ (e.g. a custom-race NPC uses a different femalebody NIF).
	if (showBody) {
		if (canvas && context)
			canvas->SetCurrent(*context);
		for (auto& name : bodyShapeNames)
			gls.DeleteMesh(name);
		bodyShapeNames.clear();
		bodyGameVerts.clear();
		LoadBodyMeshes();
		// If an outfit is currently displayed, reapply race skin TXST (or NIF
		// embedded textures from the new race body NIF) onto its bundled body
		// shapes. Otherwise the outfit keeps the previous NPC's textures.
		ReconcileBodyAndOutfitShapes();
	}

	// The NPC's remembered wig
	LoadRememberedNpcWig();
	SelectWigListEntry();

	if (showOutfit) {
		ShowOutfitSelection();
		return;
	}
	if (currentOutfit && outfitShownMale_ != ShowsMaleActor()) {
		// The outfit on display is loaded again with the models for the new NPC's sex.
		LoadOutfitMeshes(*currentOutfit);
	}
	else {
		// The outfit on display stays, the wig is the new NPC's.
		LoadNpcWig();
		if (!outfitGameVerts.empty() && !currentPresetName.empty() && currentPresetName != "(none)")
			ApplyPresetToOutfit(currentPresetName, true);
	}

	RefreshMeshOverlay();
	gls.RenderOneFrame();
}

// ---------------------------------------------------------------------------
// BodySlide preset loading and application
// ---------------------------------------------------------------------------

void LeveledListPreviewer::UpdateHeadVisibility() {
	// Hair (slot 31) and the race body parts (slots 32/33/37) are now driven
	// by ApplyRaceBodyPartVisibility, which inspects currently visible outfit
	// shapes rather than the outfit's declared-slot union.
	ApplyRaceBodyPartVisibility();
}

void LeveledListPreviewer::ReadDismemberParts(NifFile& nif, NiShape* shape, const std::string& meshName) {
	dismemberParts_.erase(meshName);
	auto* skin = shape->HasSkinInstance() ? nif.GetHeader().GetBlock<BSDismemberSkinInstance>(shape->SkinInstanceRef()) : nullptr;
	if (!skin)
		return;

	NiVector<BSDismemberSkinInstance::PartitionInfo> partInfo;
	DismemberParts parts;
	Mesh* m = gls.GetMesh(meshName);
	if (!nif.GetShapePartitions(shape, partInfo, parts.triParts) || !m || parts.triParts.size() != static_cast<size_t>(m->nTris)) {
		wxLogError("The partitions of shape '%s' can't be read (%zu triangles with a partition, %d in the mesh); all of it is drawn", meshName, parts.triParts.size(), m ? m->nTris : 0);
		return;
	}
	for (size_t i = 0; i < partInfo.size(); ++i)
		parts.ids.push_back(partInfo[i].partID);
	parts.hidden.assign(parts.ids.size(), false);
	dismemberParts_[meshName] = std::move(parts);
}

void LeveledListPreviewer::DrawPartitions(const std::string& meshName, const wornparts::Drawn& drawn) {
	auto it = dismemberParts_.find(meshName);
	Mesh* m = gls.GetMesh(meshName);
	if (it == dismemberParts_.end() || !m || !m->renderTris)
		return;
	DismemberParts& parts = it->second;

	if (parts.loggedReasons != drawn.reasons) {
		parts.loggedReasons = drawn.reasons;
		wxLogMessage("  Partitions of '%s': %s", meshName, drawn.reasons.empty() ? std::string("all drawn") : drawn.reasons);
	}

	std::vector<bool> hidden = drawn.nothing ? std::vector<bool>(parts.ids.size(), false) : drawn.hidden;
	if (hidden == parts.hidden)
		return;
	parts.hidden = std::move(hidden);

	// Only the index buffer changes: a hidden triangle becomes one without an
	// area, in the picture as in the shadow maps. Normals and skinning keep the whole mesh.
	for (int t = 0; t < m->nTris; ++t) {
		const int part = parts.triParts[t];
		const bool hide = part >= 0 && static_cast<size_t>(part) < parts.hidden.size() && parts.hidden[part];
		m->renderTris[t] = hide ? Triangle(0, 0, 0) : m->tris[t];
	}
	m->QueueUpdate(Mesh::UpdateType::Indices);
}

void LeveledListPreviewer::ForgetAddons(bool npcWig) {
	for (auto& loaded : loadedAddons_) {
		if (loaded.npcWig != npcWig)
			continue;
		for (auto& name : loaded.shapes) {
			dismemberParts_.erase(name);
			coveredShapes_.erase(name);
		}
	}
	loadedAddons_.erase(std::remove_if(loadedAddons_.begin(), loadedAddons_.end(), [&](const LoadedAddon& loaded) { return loaded.npcWig == npcWig; }), loadedAddons_.end());
}

void LeveledListPreviewer::ApplyWornPartitions() {
	std::vector<const LoadedAddon*> worn;
	for (auto& loaded : loadedAddons_) {
		const bool isWorn = loaded.npcWig ? !npcWigCovered_ : IsUseAnyPathActive(loaded.useAnyPath) && !(loaded.hair && npcWigMode_ != WigMode::Default);
		if (isWorn) {
			worn.push_back(&loaded);
			continue;
		}
		for (auto& name : loaded.shapes)
			coveredShapes_.erase(name);
	}

	// The highest priority first: a piece gives way only to pieces decided before it.
	std::stable_sort(worn.begin(), worn.end(), [](const LoadedAddon* a, const LoadedAddon* b) { return a->addon.priority > b->addon.priority; });

	shownAddonSlots_ = 0;
	std::vector<const wornparts::Addon*> shown;
	for (const LoadedAddon* loaded : worn) {
		for (auto& name : loaded->shapes) {
			// The untextured-meshes toggle and the mesh list show these shapes whole.
			auto parts = dismemberParts_.find(name);
			if (parts == dismemberParts_.end() || undrawnShapes_.count(name) || untexturedShapes.count(name))
				continue;
			const wornparts::Drawn drawn = wornparts::DrawnOfPiece(parts->second.ids, loaded->addon, shown);
			DrawPartitions(name, drawn);

			// Only a change touches the shape, so that an overlay checkbox the user clicked stays as it is.
			if (drawn.nothing == (coveredShapes_.count(name) != 0))
				continue;
			if (drawn.nothing)
				coveredShapes_.insert(name);
			else
				coveredShapes_.erase(name);
			const bool visible = IsShapeShownByDefault(name);
			gls.SetMeshVisibility(name, visible);
			auto cbIt = meshCheckboxes.find(name);
			if (cbIt != meshCheckboxes.end() && cbIt->second)
				cbIt->second->SetValue(visible);
		}

		// A piece the user unticked covers nothing. One that has no shape to
		// untick, as the game draws none of them, still has its slots.
		bool isShown = true;
		for (auto& name : loaded->shapes) {
			Mesh* m = gls.GetMesh(name);
			if (m && (m->bVisible || coveredShapes_.count(name))) {
				isShown = true;
				break;
			}
			if (IsShapeShownByDefault(name))
				isShown = false;
		}
		if (isShown) {
			shown.push_back(&loaded->addon);
			shownAddonSlots_ |= loaded->addon.slots;
		}
	}
}

void LeveledListPreviewer::ApplyRaceBodyPartVisibility() {
	ApplyWornPartitions();

	if (bodyShapeNames.empty() && headShapeNames.empty() && npcWigShapeNames_.empty() && wigShapes_.empty())
		return;

	// A wig chosen for the NPC, or no wig, takes the place of the hair pieces
	// of the outfit on display (variant switches show gated shapes again).
	if (npcWigMode_ != WigMode::Default) {
		for (auto& name : wigShapes_) {
			if (std::find(npcWigShapeNames_.begin(), npcWigShapeNames_.end(), name) != npcWigShapeNames_.end())
				continue;
			Mesh* m = gls.GetMesh(name);
			if (m && m->bVisible)
				gls.SetMeshVisibility(name, false);
		}
	}

	// Gather slot coverage from currently VISIBLE outfit shapes only. Slots
	// 32/33/37 may be contributed by either NIF dismember partitions or by
	// the piece's ARMO BOD2; every other slot is BOD2-only. Wigs only count
	// with their BOD2: nifly reports partition 32 for shapes without
	// dismember data, which would hide the race body.
	std::set<int> shownSlots;
	for (auto& sn : outfitShapeNames) {
		Mesh* m = gls.GetMesh(sn);
		if (!m || (!m->bVisible && !coveredShapes_.count(sn)))
			continue;
		auto pit = bodyShapePartMap.find(sn);
		if (pit != bodyShapePartMap.end() && !wigShapes_.count(sn)) {
			auto parts = dismemberParts_.find(sn);
			for (uint16_t p : pit->second) {
				if (p != 32 && p != 33 && p != 37)
					continue;
				// A partition that isn't drawn covers nothing.
				bool drawn = parts == dismemberParts_.end();
				for (size_t i = 0; !drawn && i < parts->second.ids.size(); ++i)
					drawn = parts->second.ids[i] == p && !parts->second.hidden[i];
				if (drawn)
					shownSlots.insert(static_cast<int>(p));
			}
		}
		auto sit = shapeArmoBodySlots.find(sn);
		if (sit != shapeArmoBodySlots.end())
			shownSlots.insert(sit->second.begin(), sit->second.end());
	}

	// The default outfit's wig gives way to a shown outfit piece on one of
	// its slots. Only a change touches the shapes, so that an unticked
	// overlay checkbox stays unticked. The overlay lists the wig while it is
	// worn; it can't rebuild here, this may run from one of its checkboxes.
	bool wigCovered = std::any_of(npcWigSlots_.begin(), npcWigSlots_.end(), [&](int slot) { return shownSlots.count(slot) != 0; });
	if (wigCovered != npcWigCovered_) {
		npcWigCovered_ = wigCovered;
		for (auto& name : npcWigShapeNames_)
			gls.SetMeshVisibility(name, !wigCovered && IsShapeShownByDefault(name));
		wxLogMessage("ApplyRaceBodyPartVisibility: default outfit wig -> %s", wigCovered ? "hide" : "show");
		CallAfter([this]() { RefreshMeshOverlay(); });
		ApplyWornPartitions();
	}

	// The slots whose partitions of the actor's own meshes are hidden: the
	// ones above and, for the other slots, those of the shown addons.
	std::set<int> coveredSlots = shownSlots;
	for (int slot = 30; slot <= 61; ++slot) {
		if (wornparts::HasSlot(shownAddonSlots_, slot) && slot != 31 && slot != 32 && slot != 33 && slot != 37 && slot != 41)
			coveredSlots.insert(slot);
	}

	// Race body parts: hide the partitions of the covered slots, and the shape
	// if that is all of them. A shape without dismember data has slots 32/33/37
	// or none. Honour the global `showBody` toggle as an upper bound.
	for (auto& raceShape : bodyShapeNames) {
		auto it = bodyShapePartMap.find(raceShape);
		if (it == bodyShapePartMap.end())
			continue;
		bool overlap = false;
		auto parts = dismemberParts_.find(raceShape);
		if (parts != dismemberParts_.end()) {
			const wornparts::Drawn drawn = wornparts::DrawnOfActor(parts->second.ids, coveredSlots);
			DrawPartitions(raceShape, drawn);
			overlap = drawn.nothing;
		}
		else {
			overlap = std::any_of(it->second.begin(), it->second.end(), [&](uint16_t p) { return (p == 32 || p == 33 || p == 37) && shownSlots.count(static_cast<int>(p)); });
		}
		raceBodyShapeCovered_[raceShape] = overlap;
		bool desired = showBody && !overlap;
		Mesh* m = gls.GetMesh(raceShape);
		if (m && m->bVisible != desired) {
			gls.SetMeshVisibility(raceShape, desired);
			wxLogMessage("ApplyRaceBodyPartVisibility: race body shape '%s' -> %s", raceShape, desired ? "show" : "hide");
			auto cbIt = meshCheckboxes.find(raceShape);
			if (cbIt != meshCheckboxes.end() && cbIt->second)
				cbIt->second->SetValue(desired);
		}
	}

	// Hair: a shown wig replaces all of it. Another piece hides the hair's
	// partitions of its hair slots: 31 / 41, or 131 / 141 as head parts number
	// them. The other head shapes have partitions to hide too (the ears, 143).
	// Only a change touches the shapes, so that an overlay checkbox the user
	// clicked stays as it is.
	bool wigShown = std::any_of(wigShapes_.begin(), wigShapes_.end(), [&](const std::string& name) {
		Mesh* m = gls.GetMesh(name);
		return m && m->bVisible;
	});
	for (const auto& meshName : headShapeNames) {
		const bool isHair = headHairShapes_.count(meshName) != 0;
		bool covered = isHair && wigShown;
		auto it = bodyShapePartMap.find(meshName);
		auto parts = dismemberParts_.find(meshName);
		if (parts != dismemberParts_.end()) {
			const wornparts::Drawn drawn = wornparts::DrawnOfActor(parts->second.ids, coveredSlots);
			DrawPartitions(meshName, drawn);
			covered = covered || drawn.nothing;
		}
		else if (isHair && !covered && it != bodyShapePartMap.end()) {
			for (int slot : {31, 41}) {
				if (shownSlots.count(slot) && (it->second.count(slot) || it->second.count(slot + 100)))
					covered = true;
			}
		}
		bool& known = hairShapeCovered_[meshName];
		if (covered == known)
			continue;
		known = covered;
		gls.SetMeshVisibility(meshName, !covered);
		wxLogMessage("ApplyRaceBodyPartVisibility: head shape '%s' -> %s", meshName, covered ? "hide" : "show");
		auto cbIt = meshCheckboxes.find(meshName);
		if (cbIt != meshCheckboxes.end() && cbIt->second)
			cbIt->second->SetValue(!covered);
	}
}

void LeveledListPreviewer::UpdateActiveSlotsAndVisibility() {
	if (!currentOutfit)
		return;

	outfitDeclaredSlots.clear();
	for (auto& piece : currentOutfit->pieces) {
		if (!piece.useAnyPath.empty()) {
			// Pieces sitting behind a gate only contribute slots when every
			// gate on their path is currently selected. During initial load
			// (before useAnyGroups_ is populated) treat the first variant as
			// active for every gate to match the default activeIndex = 0.
			if (useAnyGroups_.empty()) {
				if (!IsFirstVariantPath(piece.useAnyPath))
					continue;
			}
			else if (!IsUseAnyPathActive(piece.useAnyPath)) {
				continue;
			}
		}
		for (int slot : piece.bodySlots)
			outfitDeclaredSlots.insert(slot);
	}

	UpdateHeadVisibility();
}

void LeveledListPreviewer::LoadPresetList() {
	if (!presetCombo)
		return;

	std::string projectPath = Config["ProjectPath"];
	if (projectPath.empty())
		projectPath = Config["AppDir"];
	std::string presetsDir = projectPath + "/SliderPresets";

	PresetCollection presets;
	std::vector<std::string> noGroups;
	presets.LoadPresets(presetsDir, "", noGroups, true);

	std::vector<std::string> names;
	presets.GetPresetNames(names);
	std::sort(names.begin(), names.end());

	presetCombo->Clear();
	presetCombo->Append(_("(none)"));
	for (auto& n : names)
		presetCombo->Append(wxString::FromUTF8(n));

	// Re-select previously chosen preset
	if (!currentPresetName.empty()) {
		int idx = presetCombo->FindString(wxString::FromUTF8(currentPresetName));
		if (idx != wxNOT_FOUND)
			presetCombo->SetSelection(idx);
		else
			presetCombo->SetSelection(0);
	}
	else {
		presetCombo->SetSelection(0);
	}
}

void LeveledListPreviewer::ApplyPresetToBody(const std::string& presetName, bool deferredRender) {
	if (bodyGameVerts.empty()) {
		wxLogMessage("ApplyPresetToBody: no body verts cached");
		return;
	}

	if (canvas && context)
		canvas->SetCurrent(*context);

	// "(none)" or empty → reset to the game body shape (as-built)
	if (presetName.empty() || presetName == "(none)") {
		for (auto& [shapeName, verts] : bodyGameVerts)
			gls.Update(shapeName, &verts, nullptr);
		if (!deferredRender)
			gls.RenderOneFrame();
		return;
	}

	// Load all presets
	std::string projectPath = Config["ProjectPath"];
	if (projectPath.empty())
		projectPath = Config["AppDir"];

	PresetCollection presets;
	std::vector<std::string> noGroups;
	presets.LoadPresets(projectPath + "/SliderPresets", "", noGroups, true);

	wxLogMessage("ApplyPresetToBody: preset='%s', shapes=%zu", presetName, bodyGameVerts.size());

	for (auto& [shapeName, gameVerts] : bodyGameVerts) {
		auto srcIt = shapeNifSource.find(shapeName);
		if (srcIt == shapeNifSource.end())
			continue;

		TriFile* tri = GetOrLoadTriFile(srcIt->second);
		if (!tri)
			continue;
		if (!gls.GetMesh(shapeName))
			continue;

		// Body shapes use NIF shape name directly (no prefix)
		std::vector<Vector3> verts = gameVerts;

		int applied = 0;
		auto allMorphs = tri->GetMorphs();
		auto morphIt = allMorphs.find(shapeName);
		if (morphIt == allMorphs.end())
			continue;

		for (auto& morph : morphIt->second) {
			if (morph->type != MORPHTYPE_POSITION)
				continue;

			float val = 0.0f;
			bool found = useHighWeight ? presets.GetBigPreset(presetName, morph->name, val) : presets.GetSmallPreset(presetName, morph->name, val);
			if (!found || val == 0.0f)
				continue;

			for (auto& [idx, delta] : morph->offsets) {
				if (idx < verts.size())
					verts[idx] += delta * val;
			}
			++applied;
		}

		wxLogMessage("  body shape '%s': %d morphs applied", shapeName, applied);
		gls.Update(shapeName, &verts, nullptr);
	}

	if (!deferredRender)
		gls.RenderOneFrame();
	wxLog::FlushActive();
}

void LeveledListPreviewer::ApplyPresetToHead(const std::string& presetName, bool deferredRender) {
	if (headGameVerts.empty())
		return;

	if (canvas && context)
		canvas->SetCurrent(*context);

	// "(none)" or empty → reset every head shape to its game verts.
	if (presetName.empty() || presetName == "(none)") {
		for (auto& [meshName, verts] : headGameVerts)
			gls.Update(meshName, &verts, nullptr);
		if (!deferredRender)
			gls.RenderOneFrame();
		return;
	}

	std::string projectPath = Config["ProjectPath"];
	if (projectPath.empty())
		projectPath = Config["AppDir"];

	PresetCollection presets;
	std::vector<std::string> noGroups;
	presets.LoadPresets(projectPath + "/SliderPresets", "", noGroups, true);

	wxLogMessage("ApplyPresetToHead: preset='%s', shapes=%zu", presetName, headGameVerts.size());

	int shapesTouched = 0;
	for (auto& [meshName, gameVerts] : headGameVerts) {
		auto srcIt = shapeNifSource.find(meshName);
		if (srcIt == shapeNifSource.end())
			continue;

		TriFile* tri = GetOrLoadTriFile(srcIt->second);
		if (!tri)
			continue;
		if (!gls.GetMesh(meshName))
			continue;

		auto nameIt = headShapeNifName_.find(meshName);
		if (nameIt == headShapeNifName_.end())
			continue;
		const std::string& nifShapeName = nameIt->second;

		auto allMorphs = tri->GetMorphs();
		auto morphIt = allMorphs.find(nifShapeName);
		if (morphIt == allMorphs.end())
			continue;

		std::vector<Vector3> verts = gameVerts;
		int applied = 0;
		for (auto& morph : morphIt->second) {
			if (morph->type != MORPHTYPE_POSITION)
				continue;

			float val = 0.0f;
			bool found = useHighWeight ? presets.GetBigPreset(presetName, morph->name, val) : presets.GetSmallPreset(presetName, morph->name, val);
			if (!found || val == 0.0f)
				continue;

			for (auto& [idx, delta] : morph->offsets) {
				if (idx < verts.size())
					verts[idx] += delta * val;
			}
			++applied;
		}

		wxLogMessage("  head shape '%s' (nif '%s'): %d morphs applied", meshName, nifShapeName, applied);
		gls.Update(meshName, &verts, nullptr);
		if (applied > 0)
			++shapesTouched;
	}
	wxLogMessage("ApplyPresetToHead: %d/%zu shapes had matching morphs", shapesTouched, headGameVerts.size());

	if (!deferredRender)
		gls.RenderOneFrame();
	wxLog::FlushActive();
}

void LeveledListPreviewer::ApplyPresetToOutfit(const std::string& presetName, bool deferredRender) {
	if (outfitGameVerts.empty())
		return;

	if (canvas && context)
		canvas->SetCurrent(*context);

	// "(none)" or empty → reset to game verts
	if (presetName.empty() || presetName == "(none)") {
		for (auto& [shapeName, verts] : outfitGameVerts)
			gls.Update(shapeName, &verts, nullptr);
		if (!deferredRender)
			gls.RenderOneFrame();
		return;
	}

	// Load all presets
	std::string projectPath = Config["ProjectPath"];
	if (projectPath.empty())
		projectPath = Config["AppDir"];

	PresetCollection presets;
	std::vector<std::string> noGroups;
	presets.LoadPresets(projectPath + "/SliderPresets", "", noGroups, true);

	wxLogMessage("ApplyPresetToOutfit: preset='%s', shapes=%zu", presetName, outfitGameVerts.size());

	for (auto& [displayName, gameVerts] : outfitGameVerts) {
		auto srcIt = shapeNifSource.find(displayName);
		if (srcIt == shapeNifSource.end())
			continue;

		TriFile* tri = GetOrLoadTriFile(srcIt->second);
		if (!tri)
			continue;
		if (!gls.GetMesh(displayName))
			continue;

		// Outfit shapes have a formId prefix (XXXXXXXX_) — strip it to get the NIF shape name
		auto nameIt = outfitShapeNifName_.find(displayName);
		if (nameIt == outfitShapeNifName_.end())
			continue;
		const std::string& nifShapeName = nameIt->second;

		std::vector<Vector3> verts = gameVerts;

		int applied = 0;
		auto allMorphs = tri->GetMorphs();
		auto morphIt = allMorphs.find(nifShapeName);
		if (morphIt == allMorphs.end())
			continue;

		for (auto& morph : morphIt->second) {
			if (morph->type != MORPHTYPE_POSITION)
				continue;

			float val = 0.0f;
			bool found = useHighWeight ? presets.GetBigPreset(presetName, morph->name, val) : presets.GetSmallPreset(presetName, morph->name, val);
			if (!found || val == 0.0f)
				continue;

			for (auto& [idx, delta] : morph->offsets) {
				if (idx < verts.size())
					verts[idx] += delta * val;
			}
			++applied;
		}

		wxLogMessage("  outfit shape '%s' (nif '%s'): %d morphs applied", displayName, nifShapeName, applied);
		gls.Update(displayName, &verts, nullptr);
	}

	if (!deferredRender)
		gls.RenderOneFrame();
	wxLog::FlushActive();
}

void LeveledListPreviewer::OnPresetChanged(wxCommandEvent& WXUNUSED(event)) {
	if (!presetCombo)
		return;
	currentPresetName = presetCombo->GetValue().ToStdString();
	ApplyPresetToBody(currentPresetName);
	ApplyPresetToOutfit(currentPresetName);
	ApplyPresetToHead(currentPresetName);

	actorAnim_.RestPoseChanged();
}

void LeveledListPreviewer::OnHighWeightChanged(wxCommandEvent& event) {
	useHighWeight = event.IsChecked();

	if (!showBody)
		return;

	if (canvas && context)
		canvas->SetCurrent(*context);

	// Optimization: if a preset is active and .tri files are loaded,
	// we can just re-apply presets with the new weight values without
	// reloading body NIFs from disk.
	bool presetActive = !currentPresetName.empty() && currentPresetName != "(none)";
	if (presetActive && !bodyGameVerts.empty()) {
		ApplyPresetToBody(currentPresetName);
		ApplyPresetToOutfit(currentPresetName);
		ApplyPresetToHead(currentPresetName);
		actorAnim_.RestPoseChanged();
		// Mesh set unchanged — just sync checkbox states
		SyncMeshOverlayStates();
		gls.RenderOneFrame();
		return;
	}

	// No preset active (or no morph maps) — full reload of body and outfit needed
	// for correct weight variant NIFs.
	if (currentOutfit) {
		ShowOutfitSelection();
		return;
	}

	// Fallback: no outfit on display, just reload body
	for (auto& name : bodyShapeNames)
		gls.DeleteMesh(name);
	bodyShapeNames.clear();
	bodyGameVerts.clear();

	LoadBodyMeshes();

	RefreshMeshOverlay();
	gls.RenderOneFrame();
}

// ---------------------------------------------------------------------------
// Outfit selection → 3D preview
// ---------------------------------------------------------------------------

void LeveledListPreviewer::OnOutfitSelected(wxTreeEvent& event) {
	SelectInOutfitsTree(dynamic_cast<wxTreeCtrl*>(event.GetEventObject()), event.GetItem());
}

void LeveledListPreviewer::SelectInOutfitsTree(wxTreeCtrl* tree, wxTreeItemId id) {
	if (!tree || !id.IsOk())
		return;
	auto* d = dynamic_cast<LLTreeItemData*>(tree->GetItemData(id));
	if (!d)
		return;

	if (d->kind == LLTreeItemData::Kind::DefaultOutfit) {
		selectedOutfit_ = nullptr;
		Config.SetValue(tree == planTree_ ? "LLPreviewer/LastPlanOutfit" : "LLPreviewer/LastOutfit", std::string());
		if (tree == planTree_)
			planFacts_->ChangeValue(_("The selected NPC's default outfit"));
		if (!restoringSelection_)
			ShowOutfitSelection();
		return;
	}

	if (d->kind == LLTreeItemData::Kind::PlanErrors) {
		std::string facts = "Plan files not read:\n";
		for (const std::string& error : plan_.errors)
			facts += "  " + error + "\n";
		planFacts_->ChangeValue(wxString::FromUTF8(facts));
		return;
	}

	if (d->kind == LLTreeItemData::Kind::PlanPlugin) {
		if (const placement::PluginPlan* plugin = PlanPluginOf(plan_, *d))
			planFacts_->ChangeValue(wxString::FromUTF8(PlanPluginFacts(*plugin, installDates_.Of(plugin->plugin))));
		return;
	}

	if (d->kind == LLTreeItemData::Kind::PlanOutfit) {
		if (!PlanOutfitOf(plan_, *d))
			return;
		const placement::PluginPlan& plugin = *PlanPluginOf(plan_, *d);
		const placement::Outfit& outfit = *PlanOutfitOf(plan_, *d);
		// The Outfit, or what it takes the place of
		std::optional<placement::ReplacedOutfit> replaced;
		if (planVanillaCheck_->GetValue())
			replaced = placement::FindReplaced(outfit, VanillaRecordsOf(data));
		int groupCounter = 0;
		auto entry = std::make_unique<lldata::OutfitEntry>(placement::BuildOutfitEntry(
			plugin.plugin, replaced ? replaced->outfit : outfit,
			[this](const placement::Part& part) { return data.PiecesOfRecord(part.plugin, part.formId); }, groupCounter));
		// The plan's own Parts not in the load order were logged with the plan.
		if (replaced && !entry->loadDiagnostics.empty())
			wxLogWarning("Placement Plan: %s, outfit '%s': %s", plugin.plugin, entry->name, entry->loadDiagnostics);
		planFacts_->ChangeValue(wxString::FromUTF8(PlanOutfitFacts(plugin, outfit, *entry, replaced ? &*replaced : nullptr)));
		// The entry shown so far stays alive until the new one is shown.
		std::unique_ptr<lldata::OutfitEntry> previous = std::move(planEntry_);
		planEntry_ = std::move(entry);
		selectedOutfit_ = planEntry_.get();
		Config.SetValue("LLPreviewer/LastPlanOutfit", PlanOutfitKey(plugin, outfit));
		if (!restoringSelection_)
			ShowOutfitSelection();
		if (previous && currentOutfit == previous.get())
			ClearOutfitMeshes();
		return;
	}

	if (d->kind == LLTreeItemData::Kind::Outfit) {
		if (d->topIndex < 0 || d->topIndex >= static_cast<int>(filteredOutfits.size()))
			return;
		if (d->unavailable)
			return;
		wxLogMessage("OnOutfitSelected: index=%d name='%s' isLoadingESP=%d", d->topIndex, filteredOutfits[d->topIndex]->name.c_str(), isLoadingESP_ ? 1 : 0);
		selectedOutfit_ = filteredOutfits[d->topIndex];
		Config.SetValue("LLPreviewer/LastOutfit", selectedOutfit_->name);
		// The outfit loads with the selected NPC and wig; its variant gate tree becomes the node's children.
		if (!restoringSelection_)
			ShowOutfitSelection();
		return;
	}

	if (restoringSelection_)
		return;

	if (d->kind == LLTreeItemData::Kind::Variant) {
		if (d->unavailable)
			return;
		ActivateVariantChain(d->groupId, d->variantIdx, /*descend*/ true);
		return;
	}

	if (d->kind == LLTreeItemData::Kind::Group) {
		for (auto& g : useAnyGroups_) {
			if (g.groupId == d->groupId) {
				if (!g.variants.empty())
					ActivateVariantChain(d->groupId, g.variants.front().variantIdx, /*descend*/ true);
				break;
			}
		}
	}
}

void LeveledListPreviewer::LoadOutfitMeshes(const lldata::OutfitEntry& outfit) {
	wxLogMessage("LoadOutfitMeshes: outfit='%s' pieces=%zu showBody=%d", outfit.name.c_str(), outfit.pieces.size(), showBody ? 1 : 0);
	currentOutfit = &outfit;
	outfitShownMale_ = ShowsMaleActor();

	if (canvas && context)
		canvas->SetCurrent(*context);

	// Selectively clear outfit and body meshes, keeping head meshes
	// Clean up tracking for all deleted shapes (non-head)
	{
		std::set<std::string> headSet(headShapeNames.begin(), headShapeNames.end());
		auto isNotHead = [&](const std::string& name) { return headSet.find(name) == headSet.end(); };

		ClearNpcWig();
		for (auto& name : outfitShapeNames)
			gls.DeleteMesh(name);
		for (auto& name : bodyShapeNames)
			gls.DeleteMesh(name);

		for (auto it = shapeNifSource.begin(); it != shapeNifSource.end();) {
			if (isNotHead(it->first))
				it = shapeNifSource.erase(it);
			else
				++it;
		}
		for (auto it = bodyShapePartMap.begin(); it != bodyShapePartMap.end();) {
			if (isNotHead(it->first))
				it = bodyShapePartMap.erase(it);
			else
				++it;
		}
		for (auto it = bodyGameVerts.begin(); it != bodyGameVerts.end();) {
			if (isNotHead(it->first))
				it = bodyGameVerts.erase(it);
			else
				++it;
		}
		for (auto it = shapeMaterials.begin(); it != shapeMaterials.end();) {
			if (isNotHead(it->first))
				it = shapeMaterials.erase(it);
			else
				++it;
		}
		for (auto it = shapeArmoName.begin(); it != shapeArmoName.end();) {
			if (isNotHead(it->first))
				it = shapeArmoName.erase(it);
			else
				++it;
		}
		for (auto it = shapeArmoBodySlots.begin(); it != shapeArmoBodySlots.end();) {
			if (isNotHead(it->first))
				it = shapeArmoBodySlots.erase(it);
			else
				++it;
		}

		untexturedShapes.clear();
		undrawnShapes_.clear();
		ForgetAddons(/*npcWig*/ false);

		bodyShapeNames.clear();
		outfitShapeNames.clear();
		outfitGameVerts.clear();
		outfitShapeNifName_.clear();
		wigShapes_.clear();
		useAnyGroups_.clear();
		shapeUseAnyPath_.clear();
		variantNifLoadFailures_.clear();
		loadedOutfitPieces_.clear();
		renderPieceIdx_.clear();
	}

	gls.RenderOneFrame();

	// Population algorithm is now identical for initial load and switches.
	UpdateActiveSlotsAndVisibility();

	// Load default body/hands/feet for slots NOT declared by the outfit ARMO.
	if (showBody)
		LoadBodyMeshes();

	renderPieceIdx_ = SelectPiecesForNpcRace(outfit);

	// Build the "Use Any" variant group state from the OutfitEntry's pre-built
	// gate tree BEFORE loading any piece NIFs. Loading only walks pieces on
	// the active gate path (default activeIndex = 0 everywhere); other variants
	// are loaded lazily when the user switches to them via the tree UI. This
	// keeps initial-load cost bounded when an OTFT/LVLI chain has expanded to
	// thousands of mod-injected pieces (dungeon-filler NPCs whose DOFT
	// references the heavily-patched generic bandit-gear leveled lists).
	useAnyGroups_.clear();
	for (auto& gi : outfit.useAnyGroups) {
		UseAnyGroup group;
		group.groupId = gi.groupId;
		group.activeIndex = 0;
		group.label = gi.label;
		group.parentGroupId = gi.parentGroupId;
		group.parentVariantIdx = gi.parentVariantIdx;
		for (auto& vi : gi.variants) {
			UseAnyVariant variant;
			variant.variantIdx = vi.variantIdx;
			variant.label = !vi.label.empty() ? vi.label : ("Variant " + std::to_string(vi.variantIdx));
			variant.resolved = vi.resolved;
			variant.diagnostic = vi.diagnostic;
			group.variants.push_back(std::move(variant));
		}
		useAnyGroups_.push_back(std::move(group));
	}

	// Walk all eligible pieces and load the ones whose gates are currently
	// active. EnsurePiecesLoadedForActivePath records each loaded piece in
	// loadedOutfitPieces_ so the lazy-load path on variant switch skips it.
	EnsurePiecesLoadedForActivePath();

	// Apply initial visibility for every gated shape.
	ApplyUseAnyVisibility();

	for (auto& g : useAnyGroups_) {
		wxLogMessage("  Use Any group %d ('%s', parent=%d/%d): %zu variants", g.groupId, g.label, g.parentGroupId, g.parentVariantIdx, g.variants.size());
	}

	// The NPC keeps the wig of its default outfit over this outfit.
	LoadNpcWig();

	// Apply preset to outfit pieces
	if (!outfitGameVerts.empty() && !currentPresetName.empty() && currentPresetName != "(none)")
		ApplyPresetToOutfit(currentPresetName, true);

	actorAnim_.RestPoseChanged();

	// Head mesh is preserved across outfit changes — only reload if not yet loaded
	if (headShapeNames.empty() && !currentHeadNpc.first.empty()) {
		auto& npcs = data.GetNPCs();
		for (auto& npc : npcs) {
			if (npc.Key() == currentHeadNpc) {
				LoadHeadMesh(npc);

				// Resolve per-slot NPC skin + QNAM tint if not yet done
				if (!hasNpcSkinTextures && !hasNpcTint) {
					ResolveNpcSkinTextures();
					hasNpcTint = npc.hasTint;
					if (hasNpcTint) {
						npcTintR = npc.tintR / 255.0f;
						npcTintG = npc.tintG / 255.0f;
						npcTintB = npc.tintB / 255.0f;
					}
					if (hasNpcSkinTextures || hasNpcTint) {
						wxLogMessage("LeveledListPreviewer: NPC '%s' skin resolved deferred — body='%s' hands='%s' feet='%s' tint=%s",
									 !npc.fullName.empty() ? npc.fullName : npc.editorId,
									 npcBodyPartTextures.body[0],
									 npcBodyPartTextures.hands[0],
									 npcBodyPartTextures.feet[0],
									 hasNpcTint ? "yes" : "no");
						// Drop only the previously loaded race body shapes; leave
						// outfit-shape entries in shapeTexFiles / bodyShapePartMap
						// so ReconcileBodyAndOutfitShapes (called below) can still
						// see what slots the outfit covers and retarget textures.
						for (auto& name : bodyShapeNames) {
							gls.DeleteMesh(name);
							shapeNifSource.erase(name);
							shapeMaterials.erase(name);
							shapeArmoName.erase(name);
							shapeArmoBodySlots.erase(name);
							bodyShapePartMap.erase(name);
							shapeTexFiles.erase(name);
						}
						bodyShapeNames.clear();
						bodyGameVerts.clear();
						LoadBodyMeshes();
					}
				}
				break;
			}
		}
	}

	wxLog::FlushActive();
	SetStatusText(wxString::Format(_("Outfit: %s — %zu meshes loaded"), outfit.name, outfitShapeNames.size()));

	// After all outfit pieces are loaded, hide race body shapes that duplicate
	// outfit-bundled body shapes, and apply NPC/race skin TXST to the bundled
	// body shapes so they pick up the right skin tone (per game behavior).
	ReconcileBodyAndOutfitShapes();

	RefreshMeshOverlay();
	gls.RenderOneFrame();
}

std::set<size_t> LeveledListPreviewer::SelectPiecesForNpcRace(const lldata::OutfitEntry& outfit) {
	// Determine the selected NPC's race, if any. ARMOs that contain multiple
	// ARMAs targeting different races (one ARMA per race) need to be filtered
	// to the ARMA that matches the NPC's race — otherwise we render every
	// race variant on top of each other.
	uint32_t npcRaceFid = 0;
	std::set<lldata::FormId> effectiveArmorRaces;
	if (!currentHeadNpc.first.empty()) {
		auto effRace = data.GetEffectiveNpcRace(currentHeadNpc);
		npcRaceFid = effRace.formId;
		// "Effective" set covers custom child / variant races that inherit
		// armor compatibility from a parent via the skin ARMO's ARMAs.
		effectiveArmorRaces = data.GetEffectiveArmorRaces(npcRaceFid);
	}
	if (npcRaceFid != 0) {
		std::string ras;
		for (lldata::FormId r : effectiveArmorRaces) {
			if (!ras.empty())
				ras += ",";
			char buf[24];
			std::snprintf(buf, sizeof(buf), "%llX", static_cast<unsigned long long>(r));
			ras += buf;
		}
		wxLogMessage("LeveledListPreviewer: NPC race %08X effective armor races: [%s]", npcRaceFid, ras);
	}

	// Build the set of piece indices (into outfit.pieces) we will actually
	// render. For each ARMO we pick the ARMA tier that best matches the NPC's
	// race, using the same priority the engine uses:
	//   1. ARMAs whose race (primary or additional) is exactly the NPC's race
	//   2. ARMAs whose race (primary or additional) is DefaultRace (0x19) —
	//      these are the catch-all human variants used when no race-specific
	//      ARMA exists
	//   3. ARMAs whose race is reachable via the NPC race's skin-ARMO chain
	//      (covers custom child / variant races that inherit armor
	//      compatibility from a parent race)
	//   4. Fallback: keep everything (no race info available at all)
	// This prevents e.g. the Argonian / Khajiit gauntlet variants from being
	// rendered on a Redguard NPC just because they share the broad humanoid
	// effective-race set.
	constexpr uint32_t DEFAULT_RACE_FID = 0x00000019;
	std::set<size_t> selected;
	{
		auto pieceMatchesAny = [](const lldata::OutfitPiece& p, const std::set<lldata::FormId>& set) -> bool {
			if (set.count(p.armaRaceFormId))
				return true;
			for (lldata::FormId r : p.armaAdditionalRaceFormIds) {
				if (set.count(r))
					return true;
			}
			return false;
		};

		std::set<lldata::FormId> exactRaceSet;
		if (npcRaceFid != 0)
			exactRaceSet.insert(npcRaceFid);
		std::set<lldata::FormId> defaultRaceSet{DEFAULT_RACE_FID};

		std::map<lldata::FormId, std::vector<size_t>> byArmo;
		for (size_t i = 0; i < outfit.pieces.size(); ++i)
			byArmo[outfit.pieces[i].formId].push_back(i);

		for (auto& [armoId, indices] : byArmo) {
			// Try each tier in priority order; first tier that finds a match
			// wins for this ARMO and all non-matching ARMA variants get hidden.
			auto tryTier = [&](const std::set<lldata::FormId>& tierSet, const char* tierLabel) -> bool {
				if (tierSet.empty())
					return false;
				bool anyMatch = false;
				for (size_t i : indices) {
					if (pieceMatchesAny(outfit.pieces[i], tierSet)) {
						anyMatch = true;
						break;
					}
				}
				if (!anyMatch)
					return false;
				for (size_t i : indices) {
					if (pieceMatchesAny(outfit.pieces[i], tierSet))
						selected.insert(i);
					else
						wxLogMessage("  Hiding ARMA variant of piece '%s' [%08X]: ARMA race %08X not in %s tier",
									 outfit.pieces[i].name,
									 outfit.pieces[i].formId,
									 outfit.pieces[i].armaRaceFormId,
									 tierLabel);
				}
				return true;
			};

			if (tryTier(exactRaceSet, "exact NPC race"))
				continue;
			if (tryTier(defaultRaceSet, "DefaultRace"))
				continue;
			if (tryTier(effectiveArmorRaces, "skin-ARMO race chain"))
				continue;
			// No tier matched (or no race info): keep everything.
			for (size_t i : indices)
				selected.insert(i);
		}
	}
	return selected;
}

// ---------------------------------------------------------------------------
// The wig of the NPC's default outfit
// ---------------------------------------------------------------------------

void LeveledListPreviewer::ClearNpcWig() {
	if (canvas && context)
		canvas->SetCurrent(*context);
	for (auto& name : npcWigShapeNames_) {
		gls.DeleteMesh(name);
		shapeNifSource.erase(name);
		bodyShapePartMap.erase(name);
		shapeMaterials.erase(name);
		shapeArmoName.erase(name);
		shapeArmoBodySlots.erase(name);
		outfitGameVerts.erase(name);
		outfitShapeNifName_.erase(name);
		wigShapes_.erase(name);
		untexturedShapes.erase(name);
		undrawnShapes_.erase(name);
	}
	ForgetAddons(/*npcWig*/ true);
	npcWigShapeNames_.clear();
	npcWigSlots_.clear();
	npcWigCovered_ = false;
}

// The remembered wig choices are kept as "<npc>><wig>" pairs separated by
// '|': the NPC as NpcKeyText(), the wig as "none", as the RecordKeyText() of
// the wig ARMO or wig list, or as "<list>*<the list's wig shown>". File
// names can't contain '>', '|' or '*'.
static std::map<std::string, std::string> ReadNpcWigChoices() {
	std::map<std::string, std::string> choices;
	std::string text = Config["LLPreviewer/NpcWigs"];
	size_t begin = 0;
	while (begin < text.size()) {
		size_t end = text.find('|', begin);
		if (end == std::string::npos)
			end = text.size();
		std::string entry = text.substr(begin, end - begin);
		size_t sep = entry.find('>');
		if (sep != std::string::npos && sep > 0 && sep + 1 < entry.size())
			choices[entry.substr(0, sep)] = entry.substr(sep + 1);
		begin = end + 1;
	}
	return choices;
}

// An empty `wigKey` forgets the NPC's choice (its default wig).
static void SaveNpcWigChoice(const std::string& npcKey, const std::string& wigKey) {
	std::map<std::string, std::string> choices = ReadNpcWigChoices();
	if (wigKey.empty())
		choices.erase(npcKey);
	else
		choices[npcKey] = wigKey;
	std::string text;
	for (auto& [npc, wig] : choices) {
		if (!text.empty())
			text += '|';
		text += npc + '>' + wig;
	}
	Config.SetValue("LLPreviewer/NpcWigs", text);
}

bool LeveledListPreviewer::ShowsMaleActor() const {
	const lldata::NPCEntry* npc = currentHeadNpc.first.empty() ? nullptr : data.FindNpc(currentHeadNpc);
	return npc && !npc->isFemale;
}

const std::string& LeveledListPreviewer::PieceNif(const lldata::OutfitPiece& piece) const {
	return ShowsMaleActor() && !piece.nifPathMale.empty() ? piece.nifPathMale : piece.nifPath;
}

const std::vector<lldata::TextureOverride>& LeveledListPreviewer::PieceTextureOverrides(const lldata::OutfitPiece& piece) const {
	return ShowsMaleActor() && !piece.nifPathMale.empty() ? piece.textureOverridesMale : piece.textureOverrides;
}

bool LeveledListPreviewer::IsWigPiece(const lldata::OutfitPiece& piece) {
	return IsWigModelAt(piece, PieceNif(piece));
}

bool LeveledListPreviewer::IsWigModelAt(const lldata::OutfitPiece& piece, const std::string& nifPath) {
	return ModelHairShare(piece, nifPath) >= kWigHairShare;
}

float LeveledListPreviewer::ModelHairShare(const lldata::OutfitPiece& piece, const std::string& nifPath) {
	if (nifPath.empty() || !OnlyHairSlots(piece.bodySlots))
		return 0.0f;
	// The slot condition holds for every piece that gets here, so the share
	// depends on the NIF only.
	auto cached = hairShareCache_.find(nifPath);
	if (cached != hairShareCache_.end())
		return cached->second;
	float share = 0.0f;
	std::vector<char> bytes;
	if (!data.ReadGameFile(nifPath, bytes)) {
		wxLogWarning("ModelHairShare: NIF of '%s' not found: %s", piece.name, nifPath);
	}
	else {
		std::string content(bytes.data(), bytes.size());
		std::istringstream stream(content, std::istringstream::binary);
		NifFile nif;
		if (nif.Load(stream) != 0)
			wxLogError("ModelHairShare: Failed to read NIF of '%s': %s", piece.name, nifPath);
		else
			share = HairTintShare(nif);
	}
	hairShareCache_[nifPath] = share;
	return share;
}

float LeveledListPreviewer::ArmoHairShare(lldata::FormId armo) {
	auto cached = armoHairShareCache_.find(armo);
	if (cached != armoHairShareCache_.end())
		return cached->second;
	// The ARMO's pieces: one per ARMA; a leveled list's pieces are other records'.
	float share = 0.0f;
	const lldata::OutfitEntry outfit = data.BuildOutfitFromItems({armo}, std::string());
	for (const auto& piece : outfit.pieces) {
		if (piece.formId == armo)
			share = std::max({share, ModelHairShare(piece, piece.nifPath), ModelHairShare(piece, piece.nifPathMale)});
	}
	armoHairShareCache_[armo] = share;
	return share;
}

bool LeveledListPreviewer::IsWigArmo(lldata::FormId armo) {
	return ArmoHairShare(armo) >= kWigHairShare;
}

bool LeveledListPreviewer::IsWigItem(lldata::FormId item, bool hairPieces) {
	auto passes = [&](lldata::FormId armo) {
		const float share = ArmoHairShare(armo);
		return hairPieces ? share > 0.0f : share >= kWigHairShare;
	};
	if (passes(item))
		return true;
	const std::vector<lldata::FormId> armors = data.HairSlotListArmors(item);
	return !armors.empty() && std::all_of(armors.begin(), armors.end(), passes);
}

void LeveledListPreviewer::EnsureWigChoices() {
	if (!wigChoicesDirty_)
		return;
	wigChoicesDirty_ = false;
	wxBusyCursor wait;
	wigChoices_.clear();
	for (auto& choice : data.GetWigChoices()) {
		const bool wig = choice.type == "LVLI" ? std::all_of(choice.members.begin(), choice.members.end(), [this](lldata::FormId armo) { return IsWigArmo(armo); })
											  : IsWigArmo(choice.formId);
		if (wig)
			wigChoices_.push_back(std::move(choice));
	}
	wxLogMessage("EnsureWigChoices: %zu wigs and wig lists", wigChoices_.size());
}

void LeveledListPreviewer::RefreshWigList() {
	if (!wigList_)
		return;
	EnsureWigChoices();
	std::string query = wigSearchCtrl_ ? wigSearchCtrl_->GetValue().ToStdString(wxConvUTF8) : std::string();
	std::transform(query.begin(), query.end(), query.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	const bool restoring = restoringSelection_;
	restoringSelection_ = true;
	wigList_->Freeze();
	wigList_->DeleteAllItems();
	wxTreeItemId root = wigList_->AddRoot(wxT("wigs-root"));
	auto add = [&](wxTreeItemId parent, const wxString& label, LLTreeItemData::Kind kind, lldata::FormId formId, lldata::FormId listFormId, const std::string& tooltip) {
		auto* d = new LLTreeItemData();
		d->kind = kind;
		d->formId = formId;
		d->listFormId = listFormId;
		d->tooltip = tooltip;
		return wigList_->AppendItem(parent, label, -1, -1, d);
	};
	add(root, _("(Default wig)"), LLTreeItemData::Kind::WigDefault, 0, 0, "The NPC's own wig: the one of its default outfit, worn with other outfits too unless a shown piece of the outfit uses its slots");
	add(root, _("(No wig)"), LLTreeItemData::Kind::WigNone, 0, 0, "No wig: the wigs of the shown outfit are taken away");
	for (const auto& choice : wigChoices_) {
		if (!query.empty()) {
			std::string label = choice.label;
			std::transform(label.begin(), label.end(), label.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (label.find(query) == std::string::npos)
				continue;
		}
		if (choice.type != "LVLI") {
			add(root, wxString::FromUTF8(choice.label), LLTreeItemData::Kind::Wig, choice.formId, 0, std::string());
			continue;
		}
		wxTreeItemId list = add(root, wxString::FromUTF8(choice.label) + _("  (leveled list)"), LLTreeItemData::Kind::WigList, choice.formId, 0,
								"A leveled list of wigs: in game the NPC gets one of them; its entries choose the one shown here");
		for (lldata::FormId member : choice.members)
			add(list, wxString::FromUTF8(data.RecordChoiceLabel(member)), LLTreeItemData::Kind::WigListWig, member, choice.formId, std::string());
	}
	wigList_->Thaw();
	restoringSelection_ = restoring;
	SelectWigListEntry();
}

void LeveledListPreviewer::SelectWigListEntry() {
	if (!wigList_)
		return;
	wxTreeItemId root = wigList_->GetRootItem();
	if (!root.IsOk())
		return;
	wxTreeItemId found;
	wxTreeItemIdValue cookie;
	for (wxTreeItemId item = wigList_->GetFirstChild(root, cookie); item.IsOk() && !found.IsOk(); item = wigList_->GetNextChild(root, cookie)) {
		auto* d = dynamic_cast<LLTreeItemData*>(wigList_->GetItemData(item));
		if (!d)
			continue;
		if ((npcWigMode_ == WigMode::Default && d->kind == LLTreeItemData::Kind::WigDefault) || (npcWigMode_ == WigMode::None && d->kind == LLTreeItemData::Kind::WigNone))
			found = item;
		else if (npcWigMode_ == WigMode::Chosen && d->formId == npcWigRecord_ && (d->kind == LLTreeItemData::Kind::Wig || d->kind == LLTreeItemData::Kind::WigList)) {
			found = item;
			// The wig a list shows, if it isn't the list's first one (the list's own entry stands for that)
			wxTreeItemIdValue childCookie;
			const wxTreeItemId firstChild = wigList_->GetFirstChild(item, childCookie);
			for (wxTreeItemId child = firstChild; child.IsOk(); child = wigList_->GetNextChild(item, childCookie)) {
				auto* c = dynamic_cast<LLTreeItemData*>(wigList_->GetItemData(child));
				if (c && c->formId == npcWigShown_ && child != firstChild) {
					found = child;
					break;
				}
			}
		}
	}
	const bool restoring = restoringSelection_;
	restoringSelection_ = true;
	if (found.IsOk()) {
		wigList_->SelectItem(found);
		wigList_->EnsureVisible(found);
	}
	else {
		wigList_->UnselectAll();
	}
	restoringSelection_ = restoring;
}

void LeveledListPreviewer::OnWigSearchChanged(wxCommandEvent& WXUNUSED(event)) {
	SearchSoon(WigList);
}

void LeveledListPreviewer::LoadRememberedNpcWig() {
	npcWigMode_ = WigMode::Default;
	npcWigRecord_ = 0;
	npcWigShown_ = 0;
	if (currentHeadNpc.first.empty())
		return;
	std::map<std::string, std::string> choices = ReadNpcWigChoices();
	auto remembered = choices.find(lldata::NpcKeyText(currentHeadNpc));
	if (remembered == choices.end())
		return;
	if (remembered->second == "none") {
		npcWigMode_ = WigMode::None;
		return;
	}
	// "<record>" or, for a list, "<list>*<the wig shown>"
	std::string recordKey = remembered->second;
	std::string shownKey;
	if (size_t star = recordKey.find('*'); star != std::string::npos) {
		shownKey = recordKey.substr(star + 1);
		recordKey.resize(star);
	}
	EnsureWigChoices();
	for (const auto& choice : wigChoices_) {
		if (data.RecordKeyText(choice.formId) != recordKey)
			continue;
		npcWigMode_ = WigMode::Chosen;
		npcWigRecord_ = choice.formId;
		npcWigShown_ = choice.type == "LVLI" ? choice.members.front() : choice.formId;
		for (lldata::FormId member : choice.members) {
			if (data.RecordKeyText(member) == shownKey)
				npcWigShown_ = member;
		}
		return;
	}
	wxLogWarning("LoadRememberedNpcWig: NPC '%s': the remembered wig %s isn't loaded or isn't a wig", lldata::NpcKeyText(currentHeadNpc), remembered->second);
}

void LeveledListPreviewer::SaveRememberedNpcWig() {
	if (currentHeadNpc.first.empty())
		return;
	std::string value;
	if (npcWigMode_ == WigMode::None)
		value = "none";
	else if (npcWigMode_ == WigMode::Chosen) {
		value = data.RecordKeyText(npcWigRecord_);
		if (!value.empty() && npcWigShown_ != npcWigRecord_) {
			const std::string shown = data.RecordKeyText(npcWigShown_);
			value = shown.empty() ? std::string() : value + "*" + shown;
		}
		if (value.empty()) {
			wxLogError("SaveRememberedNpcWig: the plugin of the wig %s is unknown; the choice isn't remembered", data.RecordChoiceLabel(npcWigRecord_));
			return;
		}
	}
	SaveNpcWigChoice(lldata::NpcKeyText(currentHeadNpc), value);
}

void LeveledListPreviewer::OnWigSelected(wxTreeEvent& event) {
	if (restoringSelection_)
		return;
	wxTreeItemId id = event.GetItem();
	auto* d = id.IsOk() ? dynamic_cast<LLTreeItemData*>(wigList_->GetItemData(id)) : nullptr;
	if (!d)
		return;
	WigMode mode = WigMode::Chosen;
	lldata::FormId record = 0;
	lldata::FormId shown = 0;
	switch (d->kind) {
		case LLTreeItemData::Kind::WigDefault: mode = WigMode::Default; break;
		case LLTreeItemData::Kind::WigNone: mode = WigMode::None; break;
		case LLTreeItemData::Kind::Wig: record = shown = d->formId; break;
		case LLTreeItemData::Kind::WigList: {
			record = d->formId;
			auto choice = std::find_if(wigChoices_.begin(), wigChoices_.end(), [&](const lldata::LeveledListData::RecordChoice& c) { return c.formId == record; });
			if (choice == wigChoices_.end() || choice->members.empty())
				return;
			shown = choice->members.front();
			break;
		}
		case LLTreeItemData::Kind::WigListWig:
			record = d->listFormId;
			shown = d->formId;
			break;
		default: return;
	}
	if (mode == npcWigMode_ && record == npcWigRecord_ && shown == npcWigShown_)
		return;
	// The outfit's own wigs come back with the default wig.
	const bool showOutfitWigs = npcWigMode_ != WigMode::Default && mode == WigMode::Default;
	npcWigMode_ = mode;
	npcWigRecord_ = record;
	npcWigShown_ = shown;
	SaveRememberedNpcWig();
	wxLogMessage("OnWigSelected: NPC '%s' wears %s", lldata::NpcKeyText(currentHeadNpc), mode == WigMode::Default ? std::string("its default wig") : mode == WigMode::None ? std::string("no wig") : "'" + data.RecordChoiceLabel(shown) + "'");

	if (showOutfitWigs && currentOutfit) {
		ShowOutfitSelection();
		return;
	}
	LoadNpcWig();
	if (!outfitGameVerts.empty() && !currentPresetName.empty() && currentPresetName != "(none)")
		ApplyPresetToOutfit(currentPresetName, true);

	// Says which shown piece of the outfit takes the chosen wig's place.
	if (npcWigCovered_) {
		for (auto& name : outfitShapeNames) {
			Mesh* m = gls.GetMesh(name);
			auto slots = shapeArmoBodySlots.find(name);
			if (!m || !m->bVisible || slots == shapeArmoBodySlots.end())
				continue;
			if (std::none_of(slots->second.begin(), slots->second.end(), [&](int slot) { return npcWigSlots_.count(slot) != 0; }))
				continue;
			auto armo = shapeArmoName.find(name);
			SetStatusText(wxString::Format(_("The wig is replaced by '%s' of the outfit, which uses the same slots"), wxString::FromUTF8(armo != shapeArmoName.end() ? armo->second : name)));
			break;
		}
	}
	RefreshMeshOverlay();
	gls.RenderOneFrame();
}

void LeveledListPreviewer::UpdateNpcDefaultWig() {
	if (!npcDefaultWigDirty_ && npcDefaultWigNpc_ == currentHeadNpc)
		return;
	npcDefaultWigDirty_ = false;
	npcDefaultWigNpc_ = currentHeadNpc;
	npcDefaultWig_.reset();
	const lldata::NPCEntry* npc = currentHeadNpc.first.empty() ? nullptr : data.FindNpc(currentHeadNpc);
	npcDefaultOutfit_ = npc ? data.ResolveNpcDefaultOutfit(*npc) : nullptr;
	if (!npcDefaultOutfit_)
		return;
	// The first wig of the pieces on the first variant of each gate.
	for (size_t i : SelectPiecesForNpcRace(*npcDefaultOutfit_)) {
		const lldata::OutfitPiece& piece = npcDefaultOutfit_->pieces[i];
		if (!IsFirstVariantPath(piece.useAnyPath) || !IsWigPiece(piece))
			continue;
		npcDefaultWig_ = WigOption{piece.formId, !piece.name.empty() ? piece.name : piece.editorId, piece.useAnyPath};
		break;
	}
	wxLogMessage("UpdateNpcDefaultWig: NPC '%s': the wig of its default outfit: '%s'", lldata::NpcKeyText(currentHeadNpc), npcDefaultWig_ ? npcDefaultWig_->label : std::string("none"));
}

void LeveledListPreviewer::ClearOutfitMeshes() {
	if (canvas && context)
		canvas->SetCurrent(*context);
	ClearNpcWig();
	for (auto& name : outfitShapeNames)
		gls.DeleteMesh(name);
	outfitShapeNames.clear();
	outfitGameVerts.clear();
	shapeArmoBodySlots.clear();
	untexturedShapes.clear();
	undrawnShapes_.clear();
	ForgetAddons(/*npcWig*/ false);
	wigShapes_.clear();
	useAnyGroups_.clear();
	shapeUseAnyPath_.clear();
	variantNifLoadFailures_.clear();
	loadedOutfitPieces_.clear();
	renderPieceIdx_.clear();
	currentOutfit = nullptr;
	ApplyRaceBodyPartVisibility();
}

void LeveledListPreviewer::ShowOutfitSelection() {
	const bool showingAnother = showingOutfit_;
	showingOutfit_ = true;
	const lldata::NPCEntry* npc = currentHeadNpc.first.empty() ? nullptr : data.FindNpc(currentHeadNpc);
	const lldata::OutfitEntry* outfit = selectedOutfit_ ? selectedOutfit_ : npc ? data.ResolveNpcDefaultOutfit(*npc) : nullptr;
	if (outfit) {
		LoadOutfitMeshes(*outfit);
	}
	else {
		ClearOutfitMeshes();
		if (npc && headShapeNames.empty())
			SelectNpc(*npc, /*showOutfit*/ false);
		LoadNpcWig();
		if (!outfitGameVerts.empty() && !currentPresetName.empty() && currentPresetName != "(none)")
			ApplyPresetToOutfit(currentPresetName, true);
		if (npc) {
			const std::string& name = !npc->fullName.empty() ? npc->fullName : npc->editorId;
			// "No DOFT" is normal for creatures; a DOFT that doesn't resolve means a plugin is missing.
			if (npc->defaultOutfitFormIdRaw == 0)
				SetStatusText(wxString::Format(_("NPC '%s' has no default outfit"), wxString::FromUTF8(name)));
			else
				SetStatusText(wxString::Format(_("NPC '%s' default outfit unresolvable (defined in '%s')"), wxString::FromUTF8(name), wxString::FromUTF8(npc->defaultOutfitSourcePlugin)));
		}
	}

	// The selected outfit's variants
	wxTreeCtrl* tree = OutfitsTree();
	wxTreeItemId selection = tree ? tree->GetSelection() : wxTreeItemId();
	auto* d = selection.IsOk() ? dynamic_cast<LLTreeItemData*>(tree->GetItemData(selection)) : nullptr;
	if (d && (d->kind == LLTreeItemData::Kind::Outfit || d->kind == LLTreeItemData::Kind::DefaultOutfit || d->kind == LLTreeItemData::Kind::PlanOutfit)) {
		PopulateVariantSubtree(tree, selection);
		tree->Expand(selection);
	}
	UpdateBodyTexturesButton();
	RefreshMeshOverlay();
	gls.RenderOneFrame();
	showingOutfit_ = showingAnother;
}

void LeveledListPreviewer::OnSaveOutfit(wxCommandEvent& WXUNUSED(event)) {
	// "For all listed NPCs" means those the search lists.
	ApplySearches();
	if (selectedOutfit_ && selectedOutfit_ == planEntry_.get()) {
		wxMessageBox(_("The Placement Plan's outfits aren't records of the load order, so they can't become an NPC's default outfit. Close the plan (File menu) to choose the outfit in the outfit browser."), _("Save as Default Outfit"), wxICON_INFORMATION, this);
		return;
	}
	if (currentHeadNpc.first.empty() || !data.FindNpc(currentHeadNpc)) {
		wxMessageBox(_("Select an NPC first."), _("Save as Default Outfit"), wxICON_INFORMATION, this);
		return;
	}
	// Everything the editor saves goes into the output mod; it is read with the load order.
	if (data.OutputPluginPath().empty()) {
		if (!EditOutputMod(this, DataPath()))
			return;
		LoadESPFile(lastESPFilepath);
	}
	const lldata::NPCEntry* npc = data.FindNpc(currentHeadNpc);
	if (!npc) {
		wxLogError("Save as default outfit: the NPC %s isn't loaded any more", lldata::NpcKeyText(currentHeadNpc));
		return;
	}

	// The shown outfit with the shown wig: a chosen wig (or no wig) replaces the
	// outfit's items that are wigs; with the default wig, another outfit gets
	// the wig items of the NPC's default outfit while the NPC shows that wig.
	const lldata::FormId clothing = selectedOutfit_ ? selectedOutfit_->formId : npc->defaultOutfitFormId;
	std::vector<lldata::FormId> wigItems;
	std::set<lldata::FormId> dropItems;
	if (npcWigMode_ == WigMode::Default) {
		if (!selectedOutfit_ || selectedOutfit_->formId == npc->defaultOutfitFormId) {
			SetStatusText(_("Nothing to save: the NPC shows its own default outfit and wig"));
			return;
		}
		if (!npcWigShapeNames_.empty() && !npcWigCovered_) {
			for (lldata::FormId item : data.OutfitItems(npc->defaultOutfitFormId)) {
				if (IsWigItem(item, /*hairPieces*/ false))
					wigItems.push_back(item);
			}
		}
	}
	else {
		if (npcWigMode_ == WigMode::Chosen)
			wigItems.push_back(npcWigRecord_);
		for (lldata::FormId item : data.OutfitItems(clothing)) {
			if (IsWigItem(item, /*hairPieces*/ true))
				dropItems.insert(item);
		}
	}
	if (clothing == 0 && wigItems.empty()) {
		wxMessageBox(_("Choose an outfit or a wig first."), _("Save as Default Outfit"), wxICON_INFORMATION, this);
		return;
	}

	std::vector<lldata::NpcKey> keys{currentHeadNpc};
	if (saveAllListedCheck_ && saveAllListedCheck_->GetValue()) {
		keys.clear();
		for (size_t index : filteredNpcIndices) {
			if (index < data.GetNPCs().size())
				keys.push_back(data.GetNPCs()[index].Key());
		}
		if (keys.size() > 1 &&
			wxMessageBox(wxString::Format(_("Give all %zu listed NPCs this outfit?"), keys.size()), _("Save as Default Outfit"), wxYES_NO | wxICON_QUESTION, this) != wxYES)
			return;
	}

	// Wigs the outfit keeps: nested in its leveled lists, which a new outfit can't change.
	std::vector<std::string> keptWigs;
	if (npcWigMode_ != WigMode::Default) {
		std::vector<lldata::FormId> kept;
		for (lldata::FormId item : data.OutfitItems(clothing)) {
			if (!dropItems.count(item))
				kept.push_back(item);
		}
		const lldata::OutfitEntry rest = data.BuildOutfitFromItems(kept, std::string());
		for (const auto& piece : rest.pieces) {
			const std::string label = !piece.name.empty() ? piece.name : piece.editorId;
			if (ModelHairShare(piece, piece.nifPath) > 0.0f && std::find(keptWigs.begin(), keptWigs.end(), label) == keptWigs.end())
				keptWigs.push_back(label);
		}
	}

	lldata::LeveledListData::OutfitSaveResult result;
	std::string error;
	{
		wxBusyCursor wait;
		if (!data.SaveNpcOutfit(keys, clothing, wigItems, dropItems, Config["AppDir"] + "/PluginBackups", result, error)) {
			wxMessageBox(wxString::Format(_("The outfit wasn't saved:\n%s"), wxString::FromUTF8(error)), _("Save as Default Outfit"), wxICON_ERROR, this);
			return;
		}
	}
	std::string summary = keys.size() == 1 ? npc->displayName + " got the shown outfit as default outfit" : std::to_string(result.changed) + " NPCs got the shown outfit as default outfit";
	if (!result.skipped.empty()) {
		summary += "; " + std::to_string(result.skipped.size()) + " skipped";
		wxString reasons;
		for (size_t i = 0; i < result.skipped.size() && i < 15; ++i)
			reasons += wxString::FromUTF8(result.skipped[i]) + "\n";
		if (result.skipped.size() > 15)
			reasons += wxString::Format(_("... and %zu more (see the log)"), result.skipped.size() - 15);
		wxMessageBox(wxString::Format(_("%zu NPCs got the outfit, %zu were skipped\n\n%s"), result.changed, result.skipped.size(), reasons), _("Save as Default Outfit"), wxICON_WARNING, this);
	}
	if (!keptWigs.empty()) {
		std::string names;
		for (auto& name : keptWigs)
			names += (names.empty() ? "" : ", ") + name;
		summary += "; the outfit keeps the wigs of its leveled lists: " + names;
		wxLogWarning("Save as default outfit: the outfit keeps wigs nested in its leveled lists: %s", names);
	}

	// The saved NPCs wear their new default outfit and its wig.
	for (const lldata::NpcKey& key : keys)
		SaveNpcWigChoice(lldata::NpcKeyText(key), std::string());
	npcDefaultWigDirty_ = true;
	selectedOutfit_ = nullptr;
	Config.SetValue("LLPreviewer/LastOutfit", std::string());
	LoadRememberedNpcWig();
	SelectWigListEntry();
	if (wxTreeCtrl* tree = OutfitsTree()) {
		wxTreeItemIdValue cookie;
		wxTreeItemId first = tree->GetFirstChild(tree->GetRootItem(), cookie);
		const bool restoring = restoringSelection_;
		restoringSelection_ = true;
		if (first.IsOk())
			tree->SelectItem(first);
		restoringSelection_ = restoring;
	}
	ShowOutfitSelection();
	SetStatusText(wxString::FromUTF8(summary));
}

void LeveledListPreviewer::LoadNpcWig() {
	ClearNpcWig();
	UpdateNpcDefaultWig();

	// The chosen wig, or with the default wig the one of the default outfit
	// while another outfit is on display.
	const lldata::OutfitEntry* source = nullptr;
	lldata::FormId wigArmo = 0;
	std::vector<std::pair<int, int>> path;
	if (npcWigMode_ == WigMode::Chosen && npcWigShown_ != 0) {
		npcWigSource_ = data.BuildOutfitFromItems({npcWigShown_}, data.RecordChoiceLabel(npcWigShown_));
		source = &*npcWigSource_;
		wigArmo = npcWigShown_;
	}
	else if (npcWigMode_ == WigMode::Default && npcDefaultWig_ && npcDefaultOutfit_ && !(currentOutfit && currentOutfit->formId == npcDefaultOutfit_->formId)) {
		source = npcDefaultOutfit_;
		wigArmo = npcDefaultWig_->formId;
		path = npcDefaultWig_->path;
	}

	if (source) {
		// The wig's pieces are all pieces of its ARMO on its path for the NPC's race.
		int loadedCount = 0;
		for (size_t i : SelectPiecesForNpcRace(*source)) {
			if (source->pieces[i].formId != wigArmo || source->pieces[i].useAnyPath != path)
				continue;
			// The gates of the wig's outfit don't exist in the outfit on display.
			lldata::OutfitPiece piece = source->pieces[i];
			piece.useAnyPath.clear();
			wxLogMessage("LoadNpcWig: NPC '%s' wears '%s'%s", lldata::NpcKeyText(currentHeadNpc), piece.name, npcWigMode_ == WigMode::Default ? " of its default outfit" : "");
			npcWigSlots_.insert(piece.bodySlots.begin(), piece.bodySlots.end());
			LoadOutfitPieceShapes(piece, npcWigShapeNames_, "_wig_", loadedCount, [this]() { return !npcWigCovered_; });
		}
	}
	ApplyRaceBodyPartVisibility();
}

// ---------------------------------------------------------------------------
// Texture loading (same pattern as PreviewWindow)
// ---------------------------------------------------------------------------

bool LeveledListPreviewer::AddNifShapeTextures(NifFile* fromNif, const std::string& shapeName, const std::vector<lldata::TextureOverride>* overrides, const std::string& meshName) {
	bool hasMat = false;
	std::string matFile;

	const uint8_t MAX_TEXTURE_PATHS = 10;
	std::vector<std::string> texFiles(MAX_TEXTURE_PATHS);

	NiShader* shader = nullptr;
	auto shape = fromNif->FindBlockByName<NiShape>(shapeName);
	if (shape) {
		shader = fromNif->GetShader(shape);
		if (shader) {
			if (fromNif->GetHeader().GetVersion().IsFO4() || fromNif->GetHeader().GetVersion().IsFO76()) {
				matFile = shader->name.get();
				if (!matFile.empty())
					hasMat = true;
			}
		}
	}

	std::string baseGamePath = Config["GameDataPath"];
	if (!baseGamePath.empty() && baseGamePath.back() != '/' && baseGamePath.back() != '\\')
		baseGamePath += '/';

	MaterialFile mat(MaterialFile::BGSM);
	if (hasMat) {
		matFile = std::regex_replace(matFile, std::regex("\\\\+"), "/");
		matFile = std::regex_replace(matFile, std::regex("^(.*?)/materials/", std::regex_constants::icase), "");
		matFile = std::regex_replace(matFile, std::regex("^/+"), "");
		matFile = std::regex_replace(matFile, std::regex("^(?!^materials/)", std::regex_constants::icase), "materials/");

		mat = MaterialFile(baseGamePath + matFile);

		// Case-insensitive filesystem fallback for Linux
		if (mat.Failed()) {
			std::string ciMatPath = lldata::LeveledListData::ResolveCaseInsensitive(baseGamePath, matFile);
			if (!ciMatPath.empty())
				mat = MaterialFile(ciMatPath);
		}

		if (mat.Failed()) {
			wxMemoryBuffer mdata;
			for (FSArchiveFile* archive : FSManager::archiveList()) {
				if (archive && archive->hasFile(matFile)) {
					wxMemoryBuffer outData;
					archive->fileContents(matFile, outData);
					if (!outData.IsEmpty()) {
						mdata = std::move(outData);
						break;
					}
				}
			}
			if (!mdata.IsEmpty()) {
				std::string content(static_cast<char*>(mdata.GetData()), mdata.GetDataLen());
				std::istringstream contentStream(content, std::istringstream::binary);
				mat = MaterialFile(contentStream);
			}
		}

		if (!mat.Failed()) {
			if (mat.signature == MaterialFile::BGSM) {
				texFiles[0] = mat.diffuseTexture.c_str();
				texFiles[1] = mat.normalTexture.c_str();
				texFiles[2] = mat.glowTexture.c_str();
				texFiles[3] = mat.greyscaleTexture.c_str();
				texFiles[4] = mat.envmapTexture.c_str();
				texFiles[7] = mat.smoothSpecTexture.c_str();
			}
			else if (mat.signature == MaterialFile::BGEM) {
				texFiles[0] = mat.baseTexture.c_str();
				texFiles[1] = mat.fxNormalTexture.c_str();
				texFiles[3] = mat.grayscaleTexture.c_str();
				texFiles[4] = mat.fxEnvmapTexture.c_str();
				texFiles[5] = mat.envmapMaskTexture.c_str();
			}
		}
		else if (shader) {
			hasMat = false;
			for (int i = 0; i < MAX_TEXTURE_PATHS; i++)
				fromNif->GetTextureSlot(shape, texFiles[i], i);
		}
	}
	else if (shader) {
		for (int i = 0; i < MAX_TEXTURE_PATHS; i++)
			fromNif->GetTextureSlot(shape, texFiles[i], i);
	}

	// Apply alternate texture overrides from ESP (ARMA MO3S → TXST)
	if (overrides) {
		for (auto& ovr : *overrides) {
			// Case-insensitive shape name comparison
			if (ovr.shapeName.size() == shapeName.size()
				&& std::equal(ovr.shapeName.begin(), ovr.shapeName.end(), shapeName.begin(), [](char a, char b) { return std::tolower(a) == std::tolower(b); })) {
				for (int i = 0; i < 8; i++) {
					if (!ovr.textures[i].empty())
						texFiles[kNifSlotOfTxst[i]] = ovr.textures[i];
				}
				break;
			}
		}
	}

	for (int i = 0; i < MAX_TEXTURE_PATHS; i++) {
		if (!texFiles[i].empty()) {
			texFiles[i] = std::regex_replace(texFiles[i], std::regex("\\\\+"), "/");
			texFiles[i] = std::regex_replace(texFiles[i], std::regex("^(.*?)/textures/", std::regex_constants::icase), "");
			texFiles[i] = std::regex_replace(texFiles[i], std::regex("^/+"), "");
			texFiles[i] = std::regex_replace(texFiles[i], std::regex("^(?!^textures/)", std::regex_constants::icase), "textures/");

			// Try exact path first, then case-insensitive resolution for Linux
			std::string fullPath = baseGamePath + texFiles[i];
			if (wxFileName::FileExists(fullPath)) {
				texFiles[i] = fullPath;
			}
			else {
				std::string resolved = lldata::LeveledListData::ResolveCaseInsensitive(baseGamePath, texFiles[i]);
				texFiles[i] = resolved.empty() ? fullPath : resolved;
			}
		}
	}

	std::string vShader = Config["AppDir"] + "/res/shaders/game_lighting.vert";
	std::string fShader = Config["AppDir"] + "/res/shaders/game_lighting.frag";

	TargetGame targetGame = (TargetGame)Config.GetIntValue("TargetGame");
	if (targetGame == FO4 || targetGame == FO4VR || targetGame == FO76) {
		vShader = Config["AppDir"] + "/res/shaders/fo4_default.vert";
		fShader = Config["AppDir"] + "/res/shaders/fo4_default.frag";
	}
	else if (targetGame == OB) {
		vShader = Config["AppDir"] + "/res/shaders/ob_default.vert";
		fShader = Config["AppDir"] + "/res/shaders/ob_default.frag";
	}

	// Check if we have a diffuse texture (slot 0)
	bool hasDiffuse = false;
	if (!texFiles[0].empty()) {
		if (wxFileName::FileExists(texFiles[0])) {
			hasDiffuse = true;
		}
		else {
			// Check BSA/BA2 for diffuse texture
			std::string relTex = texFiles[0];
			if (relTex.size() > baseGamePath.size() && relTex.substr(0, baseGamePath.size()) == baseGamePath)
				relTex = relTex.substr(baseGamePath.size());
			for (FSArchiveFile* archive : FSManager::archiveList()) {
				if (archive && archive->hasFile(relTex)) {
					hasDiffuse = true;
					break;
				}
			}
		}
	}

	if (!texFiles[0].empty())
		wxLogMessage("  tex[0] for '%s': %s (exists=%d)", wxString(shapeName), wxString(texFiles[0]), wxFileName::FileExists(texFiles[0]) ? 1 : 0);

	const std::string& lookupName = meshName.empty() ? shapeName : meshName;
	Mesh* m = gls.GetMesh(lookupName);
	if (!m) {
		wxLogWarning("  GetMesh returned null for '%s'", wxString(lookupName));
		return false;
	}

	GLMaterial* glMat = gls.AddMaterial(texFiles, vShader, fShader);
	if (glMat) {
		m->material = glMat;
		shapeMaterials[lookupName] = glMat;
		shapeTexFiles[lookupName] = texFiles;

		if (hasMat)
			m->UpdateFromMaterialFile(mat);

		gls.UpdateShaders(m);
	}
	else {
		wxLogWarning("  AddMaterial returned null for '%s'", wxString(shapeName));
	}

	wxLogMessage("  result for '%s': hasDiffuse=%d glMat=%s visible=%d", wxString(shapeName), hasDiffuse ? 1 : 0, glMat ? "ok" : "NULL", m->bVisible ? 1 : 0);

	return !texFiles[0].empty();
}

// ---------------------------------------------------------------------------
// Mesh list overlay
// ---------------------------------------------------------------------------

void LeveledListPreviewer::RepositionMeshOverlay() {
	if (!meshOverlayPanel || !canvas)
		return;
	wxPoint pos = canvas->GetPosition();
	meshOverlayPanel->SetPosition(pos + wxPoint(5, 5));
}

void LeveledListPreviewer::SyncMeshOverlayStates() {
	// Full rebuild to keep NIF-group checkboxes in sync
	RefreshMeshOverlay();
}

void LeveledListPreviewer::SwitchUseAnyVariant(size_t groupIdx, int newVariantIdx) {
	if (groupIdx >= useAnyGroups_.size())
		return;
	auto& group = useAnyGroups_[groupIdx];
	if (newVariantIdx < 0 || newVariantIdx >= static_cast<int>(group.variants.size()))
		return;
	if (newVariantIdx == group.activeIndex)
		return;

	group.activeIndex = newVariantIdx;
	wxLogMessage("  Switched Use Any group %d to variant %d ('%s')", group.groupId, newVariantIdx, group.variants[newVariantIdx].label);

	// The newly active variant's pieces may not have been loaded yet (initial
	// outfit load only walks the all-zero gate path). Pull them in now so
	// visibility flipping has shapes to act on.
	EnsurePiecesLoadedForActivePath();

	// Re-evaluate visibility for every gated shape — switching this group may
	// have also (de)activated dependent child groups deeper in the tree.
	ApplyUseAnyVisibility();

	// Use exactly the same algorithm as initial load for re-calculating slots and visibility
	UpdateActiveSlotsAndVisibility();

	gls.RenderOneFrame();
	RefreshMeshOverlay();
}

void LeveledListPreviewer::ActivateVariantChain(int groupId, int variantIdx, bool descend) {
	// Walk up ancestors activating the variant slot that gates each group.
	// `seen` guards against malformed cycles.
	std::set<int> seen;
	int curGid = groupId;
	int curVid = variantIdx;
	while (curGid >= 0 && seen.insert(curGid).second) {
		// Find group by id.
		size_t gi = 0;
		for (; gi < useAnyGroups_.size(); ++gi)
			if (useAnyGroups_[gi].groupId == curGid)
				break;
		if (gi >= useAnyGroups_.size())
			break;
		auto& group = useAnyGroups_[gi];
		// Translate variantIdx → index into group.variants vector.
		int newIdx = -1;
		for (size_t i = 0; i < group.variants.size(); ++i) {
			if (group.variants[i].variantIdx == curVid) {
				newIdx = static_cast<int>(i);
				break;
			}
		}
		if (newIdx >= 0 && newIdx != group.activeIndex) {
			group.activeIndex = newIdx;
			wxLogMessage("  Tree activated group %d variant %d ('%s')", group.groupId, curVid, group.variants[newIdx].label);
		}
		// Step up.
		curGid = group.parentGroupId;
		curVid = group.parentVariantIdx;
	}

	if (descend) {
		// For every group whose parent variant is now active, ensure its
		// activeIndex stays at a valid slot (default to 0 if unset).
		// Iterate to a fixed point — a newly activated child may itself enable
		// further descendants.
		bool changed = true;
		int guard = 0;
		while (changed && guard++ < 64) {
			changed = false;
			for (auto& g : useAnyGroups_) {
				if (g.parentGroupId < 0)
					continue;
				// Find parent group.
				const UseAnyGroup* parent = nullptr;
				for (auto& cand : useAnyGroups_) {
					if (cand.groupId == g.parentGroupId) {
						parent = &cand;
						break;
					}
				}
				if (!parent)
					continue;
				if (parent->activeIndex < 0 || parent->activeIndex >= static_cast<int>(parent->variants.size()))
					continue;
				if (parent->variants[parent->activeIndex].variantIdx != g.parentVariantIdx)
					continue;
				// This child group is reachable. If activeIndex is out of
				// range or currently 0 and that's also valid, nothing to do.
				if (g.activeIndex < 0 || g.activeIndex >= static_cast<int>(g.variants.size())) {
					if (!g.variants.empty()) {
						g.activeIndex = 0;
						changed = true;
					}
				}
			}
		}
	}

	// Lazy-load any piece whose gates just opened.
	EnsurePiecesLoadedForActivePath();

	ApplyUseAnyVisibility();
	UpdateActiveSlotsAndVisibility();
	gls.RenderOneFrame();
	RefreshMeshOverlay();
}

void LeveledListPreviewer::PopulateVariantSubtree(wxTreeCtrl* tree, wxTreeItemId parent) {
	if (!tree || !parent.IsOk())
		return;

	// Remove any previously-built variant children so repeated selects re-sync
	// with the freshly-loaded outfit.
	tree->DeleteChildren(parent);
	if (useAnyGroups_.empty())
		return;

	// Precompute "does any renderable piece exist on this gate slot?" to drive
	// the greyed-out status. A variant slot counts as available when at least
	// one race-tier-eligible piece with a NIF path walks through (groupId,
	// variantIdx). We deliberately read from `currentOutfit->pieces` (every
	// variant's pieces, loaded or not) rather than `shapeUseAnyPath_` (only
	// loaded shapes) because pieces on inactive variants are lazy-loaded and
	// wouldn't yet have registered any shape.
	std::set<std::pair<int, int>> slotsWithShapes;
	if (currentOutfit) {
		for (size_t i = 0; i < currentOutfit->pieces.size(); ++i) {
			auto& p = currentOutfit->pieces[i];
			if (PieceNif(p).empty())
				continue;
			if (!renderPieceIdx_.empty() && !renderPieceIdx_.count(i))
				continue;
			for (auto& step : p.useAnyPath)
				slotsWithShapes.insert(step);
		}
	}

	// Build adjacency: children of each (groupId, variantIdx) slot.
	std::map<std::pair<int, int>, std::vector<const UseAnyGroup*>> childrenByGateSlot;
	std::vector<const UseAnyGroup*> topLevel;
	for (auto& g : useAnyGroups_) {
		if (g.parentGroupId < 0)
			topLevel.push_back(&g);
		else
			childrenByGateSlot[{g.parentGroupId, g.parentVariantIdx}].push_back(&g);
	}

	std::function<void(wxTreeItemId, const UseAnyGroup*)> addGroup;
	addGroup = [&](wxTreeItemId parentNode, const UseAnyGroup* g) {
		std::string groupLabel = !g->label.empty() ? g->label : ("Group " + std::to_string(g->groupId));
		auto* gdata = new LLTreeItemData();
		gdata->kind = LLTreeItemData::Kind::Group;
		gdata->groupId = g->groupId;
		wxTreeItemId groupNode = tree->AppendItem(parentNode, wxString::FromUTF8(groupLabel), -1, -1, gdata);

		for (size_t vi = 0; vi < g->variants.size(); ++vi) {
			auto& v = g->variants[vi];
			auto* vdata = new LLTreeItemData();
			vdata->kind = LLTreeItemData::Kind::Variant;
			vdata->groupId = g->groupId;
			vdata->variantIdx = v.variantIdx;

			// Renderability: variant is unavailable when no piece in the
			// resolved outfit walks through this gate slot. Sub-LVLI gates
			// don't carry their own shapes; for those we check whether ANY
			// descendant has shapes.
			bool hasShape = slotsWithShapes.count({g->groupId, v.variantIdx}) > 0;
			if (!hasShape) {
				// Walk descendants — gates that recurse may still produce
				// something downstream.
				std::function<bool(int, int)> anyShapeBelow = [&](int gid, int vid) -> bool {
					auto cit = childrenByGateSlot.find({gid, vid});
					if (cit == childrenByGateSlot.end())
						return false;
					for (const UseAnyGroup* child : cit->second) {
						for (auto& cv : child->variants) {
							if (slotsWithShapes.count({child->groupId, cv.variantIdx}))
								return true;
							if (anyShapeBelow(child->groupId, cv.variantIdx))
								return true;
						}
					}
					return false;
				};
				hasShape = anyShapeBelow(g->groupId, v.variantIdx);
			}
			vdata->unavailable = !hasShape;
			if (!hasShape) {
				// Collect every diagnostic in this subtree (the variant itself
				// plus all descendants reachable through nested gates). Each
				// problem-variant — unresolved ref, resolved-but-zero-pieces,
				// or piece-with-missing-NIF — carries its own diagnostic.
				std::function<void(int, int, std::set<std::string>&)> collectDiags = [&](int gid, int vid, std::set<std::string>& bag) {
					// NIF-load failures recorded at piece-load time.
					auto nifIt = variantNifLoadFailures_.find({gid, vid});
					if (nifIt != variantNifLoadFailures_.end()) {
						for (auto& missingPath : nifIt->second)
							bag.insert("NIF file not found on disk: " + missingPath);
					}
					auto cit = childrenByGateSlot.find({gid, vid});
					if (cit == childrenByGateSlot.end())
						return;
					for (const UseAnyGroup* child : cit->second) {
						for (auto& cv : child->variants) {
							if (!cv.diagnostic.empty())
								bag.insert(cv.diagnostic);
							collectDiags(child->groupId, cv.variantIdx, bag);
						}
					}
				};
				std::set<std::string> diags;
				if (!v.diagnostic.empty())
					diags.insert(v.diagnostic);
				collectDiags(g->groupId, v.variantIdx, diags);

				if (diags.empty()) {
					vdata->tooltip = "This variant has no resolvable pieces, but no per-variant diagnostic was captured. Likely cause: a piece was produced and a shape was registered, yet the shape didn't reach this variant's gate path (a tagging bug in shape registration).";
				}
				else if (diags.size() == 1) {
					vdata->tooltip = *diags.begin();
				}
				else {
					std::string aggregated = std::to_string(diags.size()) + " distinct problem(s) under this variant:\n";
					int n = 0;
					for (auto& d : diags) {
						if (++n > 6) {
							aggregated += "  • (and " + std::to_string(diags.size() - 6) + " more)";
							break;
						}
						aggregated += "  • " + d + "\n";
					}
					vdata->tooltip = aggregated;
				}
			}

			wxTreeItemId varNode = tree->AppendItem(groupNode, wxString::FromUTF8(v.label), -1, -1, vdata);
			if (vdata->unavailable)
				tree->SetItemTextColour(varNode, wxColour(150, 150, 150));
			if (static_cast<int>(vi) == g->activeIndex)
				tree->SetItemBold(varNode, true);

			auto cit = childrenByGateSlot.find({g->groupId, v.variantIdx});
			if (cit != childrenByGateSlot.end())
				for (const UseAnyGroup* child : cit->second)
					addGroup(varNode, child);
		}
		tree->Expand(groupNode);
	};

	for (const UseAnyGroup* g : topLevel)
		addGroup(parent, g);
}

void LeveledListPreviewer::OnTreeItemTooltip(wxTreeEvent& event) {
	wxTreeCtrl* tree = dynamic_cast<wxTreeCtrl*>(event.GetEventObject());
	if (!tree)
		return;
	wxTreeItemId id = event.GetItem();
	if (!id.IsOk())
		return;
	auto* d = dynamic_cast<LLTreeItemData*>(tree->GetItemData(id));
	if (!d || d->tooltip.empty())
		return;
	event.SetToolTip(wxString::FromUTF8(d->tooltip));
}

bool LeveledListPreviewer::IsUseAnyPathActive(const std::vector<std::pair<int, int>>& path) const {
	// Index lookup is linear (typical group count is small — order of magnitude
	// of LVLI depth, single digits in practice).
	for (auto& [gid, vid] : path) {
		const UseAnyGroup* g = nullptr;
		for (auto& cand : useAnyGroups_) {
			if (cand.groupId == gid) {
				g = &cand;
				break;
			}
		}
		if (!g)
			return false;
		if (g->activeIndex < 0 || g->activeIndex >= static_cast<int>(g->variants.size()))
			return false;
		if (g->variants[g->activeIndex].variantIdx != vid)
			return false;
	}
	return true;
}

bool LeveledListPreviewer::IsUseAnyPathActiveOrDefault(const std::vector<std::pair<int, int>>& path) const {
	if (path.empty())
		return true;
	// First-time load: useAnyGroups_ is populated only after the initial
	// piece sweep finishes, so during that sweep every gate's activeIndex
	// is conceptually 0. A piece is "active" iff its path is all-zero.
	if (useAnyGroups_.empty())
		return IsFirstVariantPath(path);
	return IsUseAnyPathActive(path);
}

void LeveledListPreviewer::EnsurePiecesLoadedForActivePath() {
	if (!currentOutfit)
		return;

	int loadedCount = static_cast<int>(outfitShapeNames.size());
	bool anyNew = false;
	for (size_t i = 0; i < currentOutfit->pieces.size(); ++i) {
		if (loadedOutfitPieces_.count(i))
			continue;
		if (!renderPieceIdx_.count(i))
			continue;
		const lldata::OutfitPiece& piece = currentOutfit->pieces[i];
		if (!IsUseAnyPathActiveOrDefault(piece.useAnyPath))
			continue;
		// Marked as loaded up-front so a partial load (e.g. unresolved NIF)
		// still prevents endless re-attempts on subsequent variant switches.
		loadedOutfitPieces_.insert(i);
		// The actor wears the piece while its Use Any variants are active.
		LoadOutfitPieceShapes(piece, outfitShapeNames, /*namePrefix*/ std::string{}, loadedCount, [this, path = piece.useAnyPath]() {
			return path.empty() || IsUseAnyPathActive(path);
		});
		anyNew = true;
	}

	if (anyNew) {
		// Newly loaded shapes need the same downstream treatment a fresh outfit
		// load gets: re-skin body-chain bundled shapes from the NPC, re-apply
		// the active BodySlide preset morphs, and refresh the overlay panel.
		// SMP toggle / simulator sync is handled by the caller path that
		// invoked the variant switch (which already pumps these where needed).
		ReconcileBodyAndOutfitShapes();
		if (!outfitGameVerts.empty() && !currentPresetName.empty() && currentPresetName != "(none)")
			ApplyPresetToOutfit(currentPresetName, true);
	}
}

void LeveledListPreviewer::LoadOutfitPieceShapes(const lldata::OutfitPiece& piece, std::vector<std::string>& shapeNames, const std::string& namePrefix, int& loadedCount, ActorAnimation::WornCheck worn) {
	const std::string& nifPath = PieceNif(piece);
	if (nifPath.empty()) {
		wxLogMessage("  Piece '%s' [%08X]: no model path, skipping", piece.name, piece.formId);
		return;
	}

	wxLogMessage("  Piece '%s' [%08X]: nifPath=%s (path depth=%zu)", piece.name, piece.formId, nifPath, piece.useAnyPath.size());

	// When in low weight mode, try the _0.nif variant of the piece
	std::string piecePath = nifPath;
	if (!useHighWeight && piecePath.size() > 6) {
		std::string ending = piecePath.substr(piecePath.size() - 6);
		std::string endingLower = ending;
		std::transform(endingLower.begin(), endingLower.end(), endingLower.begin(), ::tolower);
		if (endingLower == "_1.nif") {
			std::string lowPath = piecePath.substr(0, piecePath.size() - 6) + "_0.nif";
			std::string resolvedLow = data.ResolveNifPath(lowPath);
			if (!resolvedLow.empty()) {
				piecePath = lowPath;
				wxLogMessage("  Using low weight variant: %s", piecePath);
			}
		}
	}

	std::string resolvedPath = data.ResolveNifPath(piecePath);
	if (resolvedPath.empty()) {
		wxLogWarning("  NIF not found: %s", piecePath);
		// Record the missing NIF against every gate slot in the piece's
		// useAnyPath so the variant-tree tooltip can attribute the failure
		// to the right (groupId, variantIdx). Empty path means an
		// unconditional piece (no gating), nothing to record.
		for (auto& slot : piece.useAnyPath)
			variantNifLoadFailures_[slot].insert(piecePath);
		return;
	}

	wxLogMessage("  Resolved to: %s", resolvedPath);

	// Load NIF file
	NifFile nif;
	std::string fullPath = resolvedPath;
	bool nifOk = false;

	// If resolvedPath is relative (from archive), try loading from archive
	if (resolvedPath == piecePath) {
		// Try loading from BSA/BA2
		for (FSArchiveFile* archive : FSManager::archiveList()) {
			if (archive && archive->hasFile(piecePath)) {
				wxMemoryBuffer outData;
				archive->fileContents(piecePath, outData);
				if (!outData.IsEmpty()) {
					std::string content(static_cast<char*>(outData.GetData()), outData.GetDataLen());
					std::istringstream stream(content, std::istringstream::binary);
					if (nif.Load(stream) == 0) {
						nifOk = true;
						break;
					}
				}
			}
		}
		if (!nifOk)
			return; // Could not load from archive
	}
	else {
		// Loose file
		if (nif.Load(fullPath) != 0)
			return;
	}

	// Add all shapes from NIF.
	// Prefix each shape name with the piece's FormID and an index to avoid
	// collisions when one ARMO has multiple pieces/NIFs (ARMAs) or when
	// multiple pieces share shape names.
	char piecePrefixBuf[32];
	std::snprintf(piecePrefixBuf, sizeof(piecePrefixBuf), "%08X_%d_", piece.formId, loadedCount);
	std::string piecePrefix = namePrefix + piecePrefixBuf;

	// Try to pre-load .tri file for this piece NIF
	TriFile* pieceTri = GetOrLoadTriFile(piecePath);

	const bool isHair = OnlyHairSlots(piece.bodySlots) && HairTintShare(nif) > 0.0f;

	LoadedAddon loadedAddon;
	loadedAddon.addon.name = !piece.name.empty() ? piece.name : piece.editorId;
	loadedAddon.addon.slots = piece.armaSlotFlags;
	loadedAddon.addon.priority = ShowsMaleActor() ? piece.armaPriorityMale : piece.armaPriorityFemale;
	loadedAddon.useAnyPath = piece.useAnyPath;
	loadedAddon.hair = isHair;
	loadedAddon.npcWig = &shapeNames == &npcWigShapeNames_;
	wxLogMessage("  Addon slots [%s], priority %d", JoinSlots(piece.armaBodySlots), loadedAddon.addon.priority);

	std::vector<std::pair<NiShape*, Mesh*>> modelMeshes;
	for (auto& shapeName : nif.GetShapeNames()) {
		std::string displayName = piecePrefix + shapeName;
		Mesh* m = gls.AddMeshFromNif(&nif, shapeName, displayName, nullptr, false);
		if (!m)
			continue;
		lighting_.SetShapeFlags(m->shapeName, GameLighting::ReadShapeFlags(nif, nif.FindBlockByName<NiShape>(shapeName)));

		outfitShapeNifName_[m->shapeName] = shapeName;
		loadedAddon.shapes.push_back(m->shapeName);
		if (isHair)
			wigShapes_.insert(m->shapeName);

		// Vertex colors
		const std::vector<Color4>* vcolors = nif.GetColorsForShape(shapeName);
		if (vcolors) {
			for (size_t v = 0; v < vcolors->size(); v++) {
				m->vcolors[v].x = vcolors->at(v).r;
				m->vcolors[v].y = vcolors->at(v).g;
				m->vcolors[v].z = vcolors->at(v).b;
				m->valpha[v] = vcolors->at(v).a;
			}
		}

		m->CreateBuffers();
		const std::vector<lldata::TextureOverride>& pieceOverrides = PieceTextureOverrides(piece);
		const std::vector<lldata::TextureOverride>* overrides = pieceOverrides.empty() ? nullptr : &pieceOverrides;
		// Pass original shapeName for texture override matching (overrides use NIF shape names)
		bool hasTexturePath = AddNifShapeTextures(&nif, shapeName, overrides, m->shapeName);

		// Hide helper shapes (SMP / collision / cloth-driver rigging meshes)
		// by default. A shape is hidden when ANY of these applies:
		//   1. Shader property absent — authors strip the shader so the
		//      shape never reaches the render pipeline.
		//   2. A shader without a diffuse texture path. A display choice of
		//      the previewer, not a rule of the game. A path to a missing
		//      file doesn't count: that shape stays visible in the default
		//      untextured material (mirrors BodySlide's preview behaviour).
		//      Skin-tinted shapes get the skin's textures
		//      (ReconcileBodyAndOutfitShapes), and effect shaders can draw
		//      their color without a texture.
		//   3. The Hidden flag of the shape (NiAVObject flags, bit 0).
		//   4. `BSDismemberSkinInstance` present AND all biped-range
		//      partitions (30..61) are outside the ARMA's BOD2/BODT
		//      flag set. The engine only consults dismember partitions
		//      when the shape carries one; shapes using plain
		//      `NiSkinInstance` (no partitions) bypass this gate and
		//      always render. This is why COCO Mysterious Mage shows
		//      every shape (all use plain `NiSkinInstance`) while
		//      Paragon Fey Lower's collision is hidden (uses
		//      `BSDismemberSkinInstance` with partition 32, which is
		//      not in the ARMA flags).
		// The untextured-meshes toggle shows the shapes of 1 and 2.
		std::string hideReason;
		if (auto* nifShape = nif.FindBlockByName<NiShape>(shapeName)) {
			modelMeshes.emplace_back(nifShape, m);

			NiShader* shader = nif.GetShader(nifShape);
			if (!shader) {
				untexturedShapes.insert(m->shapeName);
				hideReason = "no shader property";
			}
			else if (!hasTexturePath && !shader->IsSkinTinted() && !dynamic_cast<BSEffectShaderProperty*>(shader)) {
				untexturedShapes.insert(m->shapeName);
				hideReason = "no diffuse texture path";
			}

			if (nifShape->flags & 1) {
				undrawnShapes_.insert(m->shapeName);
				hideReason += (hideReason.empty() ? "" : ", ") + std::string("Hidden flag");
			}

			if (shader && !piece.armaBodySlots.empty() && nifShape->HasSkinInstance()) {
				auto* skinRef = nifShape->SkinInstanceRef();
				BSDismemberSkinInstance* dismember = skinRef ? nif.GetHeader().GetBlock<BSDismemberSkinInstance>(*skinRef) : nullptr;
				if (dismember) {
					NiVector<BSDismemberSkinInstance::PartitionInfo> partInfo;
					std::vector<int> triParts;
					if (nif.GetShapePartitions(nifShape, partInfo, triParts)) {
						std::set<int> armaSet(piece.armaBodySlots.begin(), piece.armaBodySlots.end());
						bool hasBipedPart = false;
						bool anyMatch = false;
						for (auto& pi : partInfo) {
							uint16_t p = pi.partID;
							if (p >= 30 && p <= 61) {
								hasBipedPart = true;
								if (armaSet.count(static_cast<int>(p))) {
									anyMatch = true;
									break;
								}
							}
						}
						if (hasBipedPart && !anyMatch) {
							undrawnShapes_.insert(m->shapeName);
							hideReason += (hideReason.empty() ? "" : ", ") + std::string("biped partitions not in ARMA slots");
						}
					}
				}
			}
		}
		if (!IsShapeShownByDefault(m->shapeName)) {
			wxLogMessage("  Hiding outfit shape '%s' (%s)", m->shapeName, hideReason);
			gls.SetMeshVisibility(m->shapeName, false);
		}
		if (std::find(shapeNames.begin(), shapeNames.end(), m->shapeName) == shapeNames.end())
			shapeNames.push_back(m->shapeName);
		shapeNifSource[m->shapeName] = piecePath;
		shapeArmoName[m->shapeName] = piece.name;
		shapeArmoBodySlots[m->shapeName] = piece.bodySlots;
		// Register this shape's full gate path so visibility evaluation can
		// AND across the chain. Empty path → unconditional, no entry needed.
		if (!piece.useAnyPath.empty())
			shapeUseAnyPath_[m->shapeName] = piece.useAnyPath;
		++loadedCount;

		// The partitions of a shape that stays visible are drawn or hidden
		// one by one (ApplyWornPartitions).
		if (auto* nifShape = nif.FindBlockByName<NiShape>(shapeName)) {
			ReadDismemberParts(nif, nifShape, m->shapeName);

			NiVector<BSDismemberSkinInstance::PartitionInfo> partInfo;
			std::vector<int> triParts;
			if (nif.GetShapePartitions(nifShape, partInfo, triParts)) {
				std::set<uint16_t> partIds;
				std::string partList;
				for (size_t i = 0; i < partInfo.size(); ++i) {
					partIds.insert(partInfo[i].partID);
					if (!partList.empty())
						partList += ",";
					partList += std::to_string(partInfo[i].partID);
				}
				if (!partIds.empty()) {
					bodyShapePartMap[m->shapeName] = partIds;
					wxLogMessage("  Outfit shape '%s' partitions: [%s]", m->shapeName, partList);
				}
			}

			// Record the shape's Skin Tint flag (BSLightingShaderProperty).
			// Outfit shapes marked skin-tinted receive the NPC's slot-resolved
			// skin TXST (NAM1 / NAM0) + QNAM tint in ReconcileBodyAndOutfitShapes; all
			// other outfit shapes keep their NIF-embedded textures.
			NiShader* outfitShader = nif.GetShader(nifShape);
			bool outfitSkinTinted = outfitShader && outfitShader->IsSkinTinted();
			shapeIsSkinTinted[m->shapeName] = outfitSkinTinted;
			if (outfitSkinTinted)
				wxLogMessage("  Outfit shape '%s' is skin-tinted", m->shapeName);
		}

		// Cache game verts for reset and .tri morphing
		if (pieceTri && m->nVerts > 0) {
			std::vector<Vector3> gameVerts(m->nVerts);
			for (int i = 0; i < m->nVerts; i++)
				gameVerts[i] = Mesh::TransformPosMeshToNif(m->verts[i]);
			outfitGameVerts[m->shapeName] = std::move(gameVerts);
			wxLogMessage("  Outfit morph: '%s' has .tri (nif shape '%s', %d verts)", m->shapeName, shapeName, m->nVerts);
		}
	}

	loadedAddons_.push_back(std::move(loadedAddon));

	fsmp::WornItem item;
	item.formId = piece.formId;
	item.name = piece.name;
	for (int slot : piece.bodySlots) {
		if (slot >= 30 && slot < 62)
			item.bipedSlots |= 1u << (slot - 30);
	}
	// The actor doesn't wear the outfit's hair pieces while a wig chosen for the NPC (or no wig) replaces them.
	if (isHair && &shapeNames == &outfitShapeNames)
		worn = [this, outfitWorn = std::move(worn)]() { return npcWigMode_ == WigMode::Default && outfitWorn(); };
	actorAnim_.RegisterModel(nif, piecePath, ActorAnimation::ModelKind::Armor, modelMeshes, std::move(worn), item, data.EngineFormId(piece.formId));
}

void LeveledListPreviewer::ApplyUseAnyVisibility() {
	for (auto& [shapeName, path] : shapeUseAnyPath_)
		gls.SetMeshVisibility(shapeName, IsUseAnyPathActive(path) && IsShapeShownByDefault(shapeName));
}

bool LeveledListPreviewer::IsShapeShownByDefault(const std::string& shapeName) const {
	if (coveredShapes_.count(shapeName))
		return false;
	if (untexturedShapes.count(shapeName))
		return showUntextured;
	return !undrawnShapes_.count(shapeName);
}

void LeveledListPreviewer::RefreshMeshOverlay() {
	if (!meshOverlayPanel)
		return;

	meshOverlayPanel->DestroyChildren();
	meshCheckboxes.clear();

	// --- Build grouped structure: category → NIF path → list of shapes ---
	struct ShapeEntry {
		std::string shapeName;
		std::string displayName;
		bool visible;
	};
	struct NifGroup {
		std::string nifPath;	 // full relative path
		std::string displayName; // short filename for display
		std::vector<ShapeEntry> shapes;
	};
	struct Category {
		std::string label;
		std::vector<NifGroup> groups;
	};

	auto buildCategory = [&](const std::string& label, const std::vector<std::string>& names, std::function<std::string(const std::string&)> displayFn) -> Category {
		Category cat;
		cat.label = label;

		// Group shapes by NIF source path, preserving order
		std::vector<std::string> orderedNifs;
		std::unordered_map<std::string, std::vector<ShapeEntry>> byNif;
		std::unordered_map<std::string, std::string> nifDisplayName; // nifPath → display name
		for (auto& n : names) {
			Mesh* m = gls.GetMesh(n);
			std::string nif = "unknown";
			auto srcIt = shapeNifSource.find(n);
			if (srcIt != shapeNifSource.end())
				nif = srcIt->second;
			if (byNif.find(nif) == byNif.end()) {
				orderedNifs.push_back(nif);
				// Prefer ARMO display name; fall back to NIF filename
				auto armoIt = shapeArmoName.find(n);
				if (armoIt != shapeArmoName.end() && !armoIt->second.empty()) {
					nifDisplayName[nif] = armoIt->second;
				}
				else {
					auto slashPos = nif.find_last_of("/\\");
					nifDisplayName[nif] = (slashPos != std::string::npos) ? nif.substr(slashPos + 1) : nif;
				}
			}
			byNif[nif].push_back({n, displayFn(n), m ? m->bVisible : true});
		}
		for (auto& nifPath : orderedNifs) {
			NifGroup grp;
			grp.nifPath = nifPath;
			grp.displayName = nifDisplayName[nifPath];
			grp.shapes = std::move(byNif[nifPath]);
			cat.groups.push_back(std::move(grp));
		}
		return cat;
	};

	std::vector<Category> categories;

	auto headCat = buildCategory("Head", headShapeNames, [](const std::string& n) -> std::string {
		if (n.size() > 6 && n.substr(0, 6) == "_head_") {
			std::string base = n.substr(6);
			// Clean up common head part shape names
			if (base.find("Eye") != std::string::npos)
				return "Eyes (" + base + ")";
			if (base.find("Teeth") != std::string::npos || base.find("Mouth") != std::string::npos)
				return "Teeth (" + base + ")";
			if (base.find("Hair") != std::string::npos)
				return "Hair (" + base + ")";
			if (base.find("Brow") != std::string::npos)
				return "Brows (" + base + ")";
			return base;
		}
		return n;
	});
	if (!headCat.groups.empty())
		categories.push_back(std::move(headCat));

	// The default outfit's wig, while the actor wears it.
	if (!npcWigCovered_) {
		auto wigCat = buildCategory("Wig", npcWigShapeNames_, [this](const std::string& n) -> std::string {
			auto it = outfitShapeNifName_.find(n);
			return it != outfitShapeNifName_.end() ? it->second : n;
		});
		if (!wigCat.groups.empty())
			categories.push_back(std::move(wigCat));
	}

	// Separate bodyShapeNames into Body, Hands, Feet categories based on partition IDs
	std::vector<std::string> bodyOnly, handsOnly, feetOnly;
	for (auto& n : bodyShapeNames) {
		auto it = bodyShapePartMap.find(n);
		if (it != bodyShapePartMap.end()) {
			if (it->second.count(33))
				handsOnly.push_back(n);
			else if (it->second.count(37))
				feetOnly.push_back(n);
			else
				bodyOnly.push_back(n);
		}
		else
			bodyOnly.push_back(n);
	}

	auto bodyOnlyCat = buildCategory("Body", bodyOnly, [](const std::string& n) -> std::string { return n; });
	if (!bodyOnlyCat.groups.empty())
		categories.push_back(std::move(bodyOnlyCat));

	auto handsOnlyCat = buildCategory("Hands", handsOnly, [](const std::string& n) -> std::string { return n; });
	if (!handsOnlyCat.groups.empty())
		categories.push_back(std::move(handsOnlyCat));

	auto feetOnlyCat = buildCategory("Feet", feetOnly, [](const std::string& n) -> std::string { return n; });
	if (!feetOnlyCat.groups.empty())
		categories.push_back(std::move(feetOnlyCat));

	// For outfit shapes, include non-gated shapes AND gated shapes whose full
	// path is currently active (so nested gates AND together — a shape behind
	// a Use Any LVLI whose chosen variant is itself another Use Any LVLI only
	// shows when both levels select it).
	std::vector<std::string> visibleOutfitShapes;
	for (auto& n : outfitShapeNames) {
		auto it = shapeUseAnyPath_.find(n);
		if (it == shapeUseAnyPath_.end()) {
			// Unconditional — always include.
			visibleOutfitShapes.push_back(n);
		}
		else if (IsUseAnyPathActive(it->second)) {
			visibleOutfitShapes.push_back(n);
		}
	}

	auto outfitCat = buildCategory("Outfit", visibleOutfitShapes, [this](const std::string& n) -> std::string {
		auto it = outfitShapeNifName_.find(n);
		if (it != outfitShapeNifName_.end())
			return it->second;
		return n;
	});
	if (!outfitCat.groups.empty())
		categories.push_back(std::move(outfitCat));

	bool hasVariantGroups = !useAnyGroups_.empty();

	if (categories.empty() && !hasVariantGroups) {
		meshOverlayPanel->Hide();
		return;
	}

	wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);

	for (auto& cat : categories) {
		// Category header (bold)
		wxStaticText* header = new wxStaticText(meshOverlayPanel, wxID_ANY, wxString::FromUTF8(cat.label));
		wxFont boldFont = header->GetFont();
		boldFont.SetWeight(wxFONTWEIGHT_BOLD);
		header->SetFont(boldFont);
		sizer->Add(header, 0, wxLEFT | wxTOP, 4);

		for (auto& grp : cat.groups) {
			bool expanded = expandedNifGroups.count(grp.nifPath) > 0;

			// NIF group row: triangle + checkbox
			wxBoxSizer* grpSizer = new wxBoxSizer(wxHORIZONTAL);

			// Expand/collapse triangle button — only if more than one shape
			bool canExpand = grp.shapes.size() > 1;
			if (canExpand) {
				wxButton* triBtn = new wxButton(meshOverlayPanel,
												wxID_ANY,
												expanded ? wxString::FromUTF8("\u25BC") : wxString::FromUTF8("\u25B6"),
												wxDefaultPosition,
												wxSize(18, 18),
												wxBU_EXACTFIT | wxBORDER_NONE);
				triBtn->SetBackgroundColour(meshOverlayPanel->GetBackgroundColour());
				std::string nifKey = grp.nifPath;
				triBtn->Bind(wxEVT_BUTTON, [this, nifKey](wxCommandEvent&) {
					if (expandedNifGroups.count(nifKey))
						expandedNifGroups.erase(nifKey);
					else
						expandedNifGroups.insert(nifKey);
					RefreshMeshOverlay();
				});
				grpSizer->Add(triBtn, 0, wxALIGN_CENTER_VERTICAL);
			}
			else {
				grpSizer->AddSpacer(18);
			}

			// The NIF-level checkbox shows the shapes shown by default (all of
			// them if there are none) and hides every shape in this group.
			bool anyByDefault = std::any_of(grp.shapes.begin(), grp.shapes.end(), [this](const ShapeEntry& e) { return IsShapeShownByDefault(e.shapeName); });
			bool allVisible = true;
			std::set<std::string> grpShown;
			for (auto& e : grp.shapes) {
				if (anyByDefault && !IsShapeShownByDefault(e.shapeName))
					continue;
				grpShown.insert(e.shapeName);
				if (!e.visible)
					allVisible = false;
			}

			wxCheckBox* grpCb = new wxCheckBox(meshOverlayPanel, wxID_ANY, wxString::FromUTF8(grp.displayName));
			grpCb->SetValue(allVisible);
			std::vector<std::string> grpShapeNames;
			for (auto& e : grp.shapes)
				grpShapeNames.push_back(e.shapeName);
			grpCb->Bind(wxEVT_CHECKBOX, [this, grpShapeNames, grpShown](wxCommandEvent& ev) {
				for (auto& sn : grpShapeNames) {
					bool vis = ev.IsChecked() && grpShown.count(sn);
					gls.SetMeshVisibility(sn, vis);
					auto cbIt = meshCheckboxes.find(sn);
					if (cbIt != meshCheckboxes.end() && cbIt->second)
						cbIt->second->SetValue(vis);
				}
				// Re-evaluate race body / hair coverage now that the visible
				// outfit shape set changed (per-shape toggle may have just
				// uncovered or covered slots 31/32/33/37).
				ApplyRaceBodyPartVisibility();
				gls.RenderOneFrame();
			});
			grpSizer->Add(grpCb, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 2);
			sizer->Add(grpSizer, 0, wxLEFT, 8);

			// Individual shape checkboxes (shown only when expanded)
			if (expanded) {
				for (auto& entry : grp.shapes) {
					wxCheckBox* cb = new wxCheckBox(meshOverlayPanel, wxID_ANY, wxString::FromUTF8(entry.displayName));
					cb->SetValue(entry.visible);
					std::string shapeName = entry.shapeName;
					std::string nifKey = grp.nifPath;
					cb->Bind(wxEVT_CHECKBOX, [this, shapeName, nifKey](wxCommandEvent& ev) {
						gls.SetMeshVisibility(shapeName, ev.IsChecked());
						// Re-evaluate race body / hair visibility based on the
						// new set of visible outfit shapes.
						ApplyRaceBodyPartVisibility();
						gls.RenderOneFrame();
					});
					sizer->Add(cb, 0, wxLEFT | wxBOTTOM, 28);
					meshCheckboxes[entry.shapeName] = cb;
				}
			}
		}
	}

	// (Variant gate selection lives in the left-side outfit/NPC trees — the
	//  overlay is intentionally limited to per-shape enable/disable toggles.)

	meshOverlayPanel->SetSizer(sizer);
	meshOverlayPanel->FitInside();

	// Size: content width + margin, use full canvas height
	wxSize canvasSize = canvas ? canvas->GetSize() : wxSize(600, 400);
	wxSize minSz = sizer->GetMinSize();
	int panelW = std::min(std::max(minSz.GetWidth() + 20, 160), 400);
	int totalH = minSz.GetHeight() + 12;
	int panelH = std::min(totalH, canvasSize.GetHeight() - 10);

	meshOverlayPanel->SetSize(wxSize(panelW, panelH));
	RepositionMeshOverlay();
	meshOverlayPanel->Layout();
	meshOverlayPanel->Show();
	meshOverlayPanel->Raise();
}

// ---------------------------------------------------------------------------
// Toggle untextured meshes
// ---------------------------------------------------------------------------

void LeveledListPreviewer::OnToggleUntextured(wxCommandEvent& event) {
	showUntextured = event.IsChecked();
	for (auto& name : untexturedShapes) {
		// Shapes of variants not selected and of a replaced wig stay hidden.
		auto path = shapeUseAnyPath_.find(name);
		bool worn = path == shapeUseAnyPath_.end() || IsUseAnyPathActive(path->second);
		if (npcWigCovered_ && std::find(npcWigShapeNames_.begin(), npcWigShapeNames_.end(), name) != npcWigShapeNames_.end())
			worn = false;
		gls.SetMeshVisibility(name, worn && showUntextured);
	}
	ApplyRaceBodyPartVisibility();
	SyncMeshOverlayStates();
	gls.RenderOneFrame();
}

void LeveledListPreviewer::OnToggleWireframe(wxCommandEvent& WXUNUSED(event)) {
	ToggleWireframe();
}

void LeveledListPreviewer::OnToggleShadows(wxCommandEvent& event) {
	Config.SetValue("ShadowsEnabled", event.IsChecked() ? "true" : "false");
	lighting_.SetShadowsEnabled(event.IsChecked());
	gls.RenderOneFrame();
}

void LeveledListPreviewer::OnToggleContactShadows(wxCommandEvent& event) {
	Config.SetValue("ContactShadowsEnabled", event.IsChecked() ? "true" : "false");
	lighting_.SetContactShadowsEnabled(event.IsChecked());
	gls.RenderOneFrame();
}

void LeveledListPreviewer::OnSunTimeChanged(wxCommandEvent& WXUNUSED(event)) {
	Config.SetValue("SunTime", sunTimeSlider_->GetValue());
	UpdateSun();
}

void LeveledListPreviewer::OnFacingChanged(wxCommandEvent& WXUNUSED(event)) {
	Config.SetValue("ActorFacing", facingChoice_->GetSelection());
	UpdateSun();
}

void LeveledListPreviewer::LoadGameSky() {
	skyLoaded_ = false;

	// The weather SkyrimClear and the climate of the worldspace Tamriel, as
	// the load order has them.
	const lldata::EngineRecord* weather = data.FindEngineRecord(data.EngineFormId("Skyrim.esm", 0x00081A));
	const lldata::EngineRecord* world = data.FindEngineRecord(data.EngineFormId("Skyrim.esm", 0x00003C));
	const lldata::EngineRecord* climate = world && world->climate ? data.FindEngineRecord(world->climate) : nullptr;
	std::array<const std::vector<uint8_t>*, 4> imageSpaceHdr{};
	for (size_t time = 0; weather && time < 4 && time < weather->imageSpaces.size(); time++) {
		if (const lldata::EngineRecord* imageSpace = data.FindEngineRecord(weather->imageSpaces[time]))
			imageSpaceHdr[time] = &imageSpace->hdr;
	}
	if (!weather || !gamesky::ReadWeather(weather->colors, weather->directionalAmbient, imageSpaceHdr, weather_)) {
		wxLogError("LeveledListPreviewer: the weather SkyrimClear (Skyrim.esm 0x00081A) is missing in the load order or has no complete colors (NAM0, DALC, the image spaces' HNAM); the meshes get neither sun nor sky light");
		lighting_.SetSun(Vector3(), Vector3(), {});
		return;
	}
	if (!climate || !gamesky::ReadClimateTiming(climate->timing, climateTiming_)) {
		wxLogError("LeveledListPreviewer: the climate of the worldspace Tamriel (Skyrim.esm 0x00003C) is missing in the load order or has no timing (TNAM); the meshes get neither sun nor sky light");
		lighting_.SetSun(Vector3(), Vector3(), {});
		return;
	}

	std::vector<std::string> errors;
	skySync_ = communityshaders::LoadSkySyncSettings(Config["GameDataPath"], errors);
	screenSpaceShadows_ = communityshaders::LoadScreenSpaceShadowsSettings(Config["GameDataPath"], errors);
	for (auto& error : errors)
		wxLogError("LeveledListPreviewer: %s", error);
	lighting_.SetContactShadowSettings(screenSpaceShadows_);
	if (screenSpaceShadows_.loaded && screenSpaceShadows_.enable)
		wxLogMessage("LeveledListPreviewer: Community Shaders' screen-space shadows: sample count %u, surface thickness %.3f, bilinear threshold %.3f, shadow contrast %.2f",
					 screenSpaceShadows_.sampleCount,
					 screenSpaceShadows_.surfaceThickness,
					 screenSpaceShadows_.bilinearThreshold,
					 screenSpaceShadows_.shadowContrast);
	else
		wxLogMessage("LeveledListPreviewer: the game has no screen-space shadows (Community Shaders' Screen Space Shadows not loaded or switched off)");
	if (GetMenuBar())
		GetMenuBar()->Enable(ID_ToggleContactShadows, lighting_.ContactShadowsAvailable() && screenSpaceShadows_.loaded && screenSpaceShadows_.enable);
	if (!gamesky::UsesAlternateSunPath(skySync_))
		wxLogWarning("LeveledListPreviewer: the game doesn't use the alternate sun path of Community Shaders' Sky Sync; the engine's own sun path isn't known, the sun follows the alternate path with Sky Sync's Vanilla angle");
	wxLogMessage("LeveledListPreviewer: sun and sky light of '%s' in the climate '%s' (sunrise %.2f-%.2f, sunset %.2f-%.2f), Sky Sync %s",
				 weather->editorId,
				 climate->editorId,
				 climateTiming_.sunriseBegin,
				 climateTiming_.sunriseEnd,
				 climateTiming_.sunsetBegin,
				 climateTiming_.sunsetEnd,
				 gamesky::UsesAlternateSunPath(skySync_) ? "alternate sun path" : (skySync_.loaded && skySync_.enabled ? "on" : "off"));
	skyLoaded_ = true;

	float sunrise = 0.0f;
	float sunset = 0.0f;
	gamesky::SunHours(climateTiming_, sunrise, sunset);
	const int first = static_cast<int>(std::ceil(sunrise * 60.0f));
	const int last = static_cast<int>(std::floor(sunset * 60.0f));
	sunTimeSlider_->SetRange(first, last);
	sunTimeSlider_->SetValue(std::clamp(Config.Exists("SunTime") ? Config.GetIntValue("SunTime") : 12 * 60, first, last));
	sunTimeSlider_->Enable();
	UpdateSun();
}

void LeveledListPreviewer::UpdateSun() {
	const int minutes = sunTimeSlider_->GetValue();
	sunTimeText_->SetLabel(wxString::Format("%02d:%02d", minutes / 60, minutes % 60));
	if (!skyLoaded_)
		return;

	const float heading = 45.0f * facingChoice_->GetSelection();
	const gamesky::Sky sky = gamesky::Evaluate(weather_, climateTiming_, skySync_, minutes / 60.0f);
	lighting_.SetSun(gamesky::WorldToModel(sky.toSun, heading), Vector3(sky.sunlight.r, sky.sunlight.g, sky.sunlight.b), gamesky::AmbientFactors(sky.ambient, heading));
	gls.RenderOneFrame();
}

void LeveledListPreviewer::OnToggleBody(wxCommandEvent& event) {
	showBody = event.IsChecked();
	for (auto& name : bodyShapeNames)
		gls.SetMeshVisibility(name, showBody);
	// Re-hide race shapes covered by the currently visible outfit.
	ApplyRaceBodyPartVisibility();
	SyncMeshOverlayStates();
	gls.RenderOneFrame();
}

// ---------------------------------------------------------------------------
// Camera controls
// ---------------------------------------------------------------------------

void LeveledListPreviewer::RightDrag(int dX, int dY) {
	gls.TurnTableCamera(dX);
	gls.PitchCamera(dY);
	gls.RenderOneFrame();
}

void LeveledListPreviewer::LeftDrag(int dX, int dY) {
	gls.PanCamera(dX, dY);
	gls.RenderOneFrame();
}

void LeveledListPreviewer::TrackMouse(int X, int Y) {
	gls.UpdateCursor(X, Y);
	gls.RenderOneFrame();
}

void LeveledListPreviewer::MouseWheel(int dW) {
	gls.DollyCamera(dW);
	gls.RenderOneFrame();
}

// ---------------------------------------------------------------------------
// Close
// ---------------------------------------------------------------------------

void LeveledListPreviewer::OnClose(wxCloseEvent& WXUNUSED(event)) {
	animRunning_ = false;
	smpRunning_ = false;
	cbpcRunning_ = false;
	actorMotion_ = false;
	actorTimer_.Stop();

	if (meshOverlayPanel)
		meshOverlayPanel->Hide();

	if (canvas && context)
		canvas->SetCurrent(*context);

	lighting_.Release();
	gls.Cleanup();
	shapeMaterials.clear();

	// Persist window layout
	bool maximized = IsMaximized();
	Config.SetBoolValue("LLPreviewer/Maximized", maximized);
	if (!maximized) {
		wxPoint pos = GetPosition();
		wxSize sz = GetSize();
		Config.SetValue("LLPreviewer/WindowX", pos.x);
		Config.SetValue("LLPreviewer/WindowY", pos.y);
		Config.SetValue("LLPreviewer/WindowW", sz.x);
		Config.SetValue("LLPreviewer/WindowH", sz.y);
	}
	if (splitter)
		Config.SetValue("LLPreviewer/SashPos", splitter->GetSashPosition());
	if (listSplitter_ && listSplitter2_) {
		Config.SetValue("LLPreviewer/NpcBoxSash", listSplitter_->GetSashPosition());
		Config.SetValue("LLPreviewer/WigBoxSash", listSplitter2_->GetSashPosition());
	}
	if (planSplitter_ && planShown_)
		Config.SetValue("LLPreviewer/PlanFactsHeight", planSplitter_->GetSize().GetHeight() - planSplitter_->GetSashPosition());
	if (outfitList) {
		// Persist selected outfit name (column widths no longer apply — the
		// outfit list is now a wxTreeCtrl).
		wxTreeItemId selId = outfitList->GetSelection();
		if (selId.IsOk()) {
			auto* d = dynamic_cast<LLTreeItemData*>(outfitList->GetItemData(selId));
			if (d && d->kind == LLTreeItemData::Kind::Outfit && d->topIndex >= 0 && d->topIndex < static_cast<int>(filteredOutfits.size()))
				Config.SetValue("LLPreviewer/LastOutfit", filteredOutfits[d->topIndex]->name);
		}
	}

	// Persist head NPC, preset, and weight
	Config.SetValue("LLPreviewer/HeadNpc", lldata::NpcKeyText(currentHeadNpc));
	Config.SetValue("LLPreviewer/PresetName", currentPresetName);
	Config.SetBoolValue("LLPreviewer/HighWeight", useHighWeight);

	int ret = Config.SaveConfig(Config["AppDir"] + "/Config.xml");
	if (ret)
		wxLogWarning("LeveledListPreviewer: failed to save Config.xml (%d).", ret);

	actorAnim_.ForgetModels();
	actorAnim_.ClearActor();

	Destroy();
	if (eventHandler) {
		wxCommandEvent closeEvent(wxEVT_LEVELEDLIST_CLOSED);
		eventHandler->ProcessEvent(closeEvent);
	}
}

// ---------------------------------------------------------------------------
// Skeleton
// ---------------------------------------------------------------------------

std::string LeveledListPreviewer::FindSkeletonNifPath() {
	std::string baseGamePath = Config["GameDataPath"];
	if (!baseGamePath.empty() && baseGamePath.back() != '/' && baseGamePath.back() != '\\')
		baseGamePath += '/';

	// Try common Skyrim skeleton paths
	static const char* candidatePaths[] = {
		"meshes/actors/character/character assets/skeleton_female.nif",
		"meshes/actors/character/character assets/skeleton.nif",
		"meshes/actors/character/character assets female/skeleton.nif",
	};

	for (auto& candidate : candidatePaths) {
		std::string fullPath = baseGamePath + candidate;
		if (wxFileName::FileExists(fullPath))
			return fullPath;

		// Case-insensitive fallback
		std::string resolved = lldata::LeveledListData::ResolveCaseInsensitive(baseGamePath, candidate);
		if (!resolved.empty())
			return resolved;
	}

	// Also try the bundled skeletons in res/
	std::string appDir = Config["AppDir"];
	std::string bundled = appDir + "/res/skeleton_female_sse.nif";
	if (wxFileName::FileExists(bundled))
		return bundled;

	return {};
}

// ---------------------------------------------------------------------------
// Actor motion: idle animation, FSMP and CBPC physics
// ---------------------------------------------------------------------------

namespace {

// An engine record as CBPC reads it.
bool ToCbpcForm(const lldata::EngineRecord* record, cbpc::Form& form) {
	if (!record)
		return false;
	static const std::map<std::string, cbpc::Form::Type> types = {
		{"KYWD", cbpc::Form::Type::Keyword},
		{"FACT", cbpc::Form::Type::Faction},
		{"CLAS", cbpc::Form::Type::Class},
		{"CSTY", cbpc::Form::Type::CombatStyle},
		{"VTYP", cbpc::Form::Type::VoiceType},
		{"RACE", cbpc::Form::Type::Race},
		{"NPC_", cbpc::Form::Type::Npc},
		{"ARMO", cbpc::Form::Type::Armor},
	};
	auto type = types.find(record->type);
	form.type = type != types.end() ? type->second : cbpc::Form::Type::Other;
	form.formId = record->formId;
	form.editorId = record->editorId;
	form.fullName = record->fullName;
	form.keywords = record->keywords;
	form.flags = record->flags;
	form.bipedSlots = record->bipedSlots;
	form.race = record->race;
	form.voiceType = record->voiceType;
	form.combatStyle = record->combatStyle;
	form.npcClass = record->npcClass;
	form.weight = record->weight;
	form.factions = record->factions;
	return true;
}

// Data-relative model path ("meshes/...") back to the form a record stores it in.
std::string RecordModelPath(const std::string& meshesPath) {
	std::string path = meshesPath;
	if (path.compare(0, 7, "meshes/") == 0)
		path.erase(0, 7);
	std::replace(path.begin(), path.end(), '/', '\\');
	return path;
}

// Frame interval of the actor in motion (~60 FPS).
constexpr std::chrono::milliseconds kActorFrameInterval(16);

// Movement keys of the 3D view, bound like the game's default controls.
enum MovementKeyBit : uint8_t {
	MoveForward = 1,
	MoveBack = 2,
	MoveLeft = 4,
	MoveRight = 8,
	MoveSneak = 16,
	MoveJump = 32
};

uint8_t MovementKeyBitOf(int keyCode) {
	switch (keyCode) {
		case 'W': return MoveForward;
		case 'S': return MoveBack;
		case 'A': return MoveLeft;
		case 'D': return MoveRight;
		case WXK_CONTROL: return MoveSneak;
		case WXK_SPACE: return MoveJump;
		default: return 0;
	}
}

// Blend durations of the game's transitions, vanilla values of the behavior
// graphs (mt_behavior.hkx, 0_master.hkx).
constexpr float kBlendMoveStart = 0.2f;	  // moveStart: moveStartTransition (blendMoveStart)
constexpr float kBlendMoveStop = 0.3f;	  // moveStop: moveStopTransition (blendMoveStop)
constexpr float kBlendSneak = 0.2f;		  // SneakStart, SneakStop: DefaultSyncBlendTransition
constexpr float kBlendDirection = 0.2f;	  // another direction while moving: the game's directional blend, synchronized
constexpr float kBlendJumpStart = 0.2f;	  // JumpStandingStart, JumpDirectionalStart (blendDefault)
constexpr float kBlendJumpFall = 0.5f;	  // JumpFall: JumpFallBlend
constexpr float kBlendJumpLand = 0.1f;	  // JumpLand: JumpLandBlend
constexpr float kBlendJumpLandEnd = 0.6f; // JumpLandEnd: JumpBlendTransitionEffect (BlendJump)

// What the held keys make the actor do on the ground: the direction and
// sneak bits, opposite directions cancelling out.
uint8_t GroundOf(uint8_t keys) {
	uint8_t ground = keys & (MoveForward | MoveBack | MoveLeft | MoveRight | MoveSneak);
	if ((ground & MoveForward) && (ground & MoveBack))
		ground &= ~(MoveForward | MoveBack);
	if ((ground & MoveLeft) && (ground & MoveRight))
		ground &= ~(MoveLeft | MoveRight);
	return ground;
}

bool Moving(uint8_t ground) {
	return (ground & (MoveForward | MoveBack | MoveLeft | MoveRight)) != 0;
}

// The animation (file name) the game plays on the ground, unarmed and running
// (the game's default); empty when standing, which shows the chosen animation.
std::string GroundClip(uint8_t ground) {
	const int forward = ((ground & MoveForward) ? 1 : 0) - ((ground & MoveBack) ? 1 : 0);
	const int right = ((ground & MoveRight) ? 1 : 0) - ((ground & MoveLeft) ? 1 : 0);
	// By (forward + 1) * 3 + (right + 1).
	static const char* const run[9] = {
		"MT_RunBackwardLeft.hkx", "MT_RunBackward.hkx", "MT_RunBackwardRight.hkx",
		"MT_RunLeft.hkx", nullptr, "MT_RunRight.hkx",
		"MT_RunForwardLeft.hkx", "MT_RunForward.hkx", "MT_RunForwardRight.hkx"};
	static const char* const sneak[9] = {
		"SneakRun_BckwrdLeft.hkx", "SneakRun_Backward.hkx", "SneakRun_BckwrdRight.hkx",
		"SneakRun_Left.hkx", "SneakMTIdle.hkx", "SneakRun_Right.hkx",
		"SneakRun_FrwrdLeft.hkx", "SneakRun_Forward.hkx", "SneakRun_FrwrdRight.hkx"};
	const char* clip = ((ground & MoveSneak) ? sneak : run)[(forward + 1) * 3 + (right + 1)];
	return clip ? clip : std::string();
}

// The game's jump animations (start, fall, land): standing, or directional
// with its sideways variants.
std::array<const char*, 3> JumpClips(uint8_t ground) {
	if (!Moving(ground))
		return {"MT_Jump.hkx", "MT_JumpFall.hkx", "MT_JumpLand.hkx"};
	if (!(ground & (MoveForward | MoveBack)) && (ground & MoveLeft))
		return {"Mt_JumpFastLeft.hkx", "MT_JumpFallLeft.hkx", "MT_JumpLandLeft.hkx"};
	if (!(ground & (MoveForward | MoveBack)) && (ground & MoveRight))
		return {"Mt_JumpFastRight.hkx", "MT_JumpFallRight.hkx", "MT_JumpLandRight.hkx"};
	return {"MT_JumpFast.hkx", "MT_JumpFall.hkx", "MT_JumpLand.hkx"};
}

std::string LowerAscii(std::string text) {
	std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
	return text;
}

// The animations of the animation dialog, filtered by a search text. A
// character can list tens of thousands of them, so the list only asks for
// the rows it draws.
class ClipListView : public wxListView {
public:
	ClipListView(wxWindow* parent, const std::vector<std::string>& clipNames)
		: wxListView(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLC_REPORT | wxLC_VIRTUAL | wxLC_NO_HEADER | wxLC_SINGLE_SEL)
		, names(clipNames) {
		lowerNames.reserve(names.size());
		for (auto& name : names)
			lowerNames.push_back(LowerAscii(name));
		AppendColumn(wxEmptyString);
		Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
			SetColumnWidth(0, GetClientSize().x);
			event.Skip();
		});
	}

	// Shows the names that contain `filter` (case-insensitive) and selects `selection` if it's one of them.
	void Filter(const std::string& filter, const std::string& selection) {
		for (long row = GetFirstSelected(); row != -1; row = GetNextSelected(row))
			Select(row, false);

		const std::string lowerFilter = LowerAscii(filter);
		shown.clear();
		for (size_t i = 0; i < names.size(); i++) {
			if (lowerNames[i].find(lowerFilter) != std::string::npos)
				shown.push_back(i);
		}
		SetItemCount(static_cast<long>(shown.size()));
		Refresh();

		for (size_t row = 0; row < shown.size(); row++) {
			if (names[shown[row]] == selection) {
				Select(static_cast<long>(row));
				Focus(static_cast<long>(row));
				EnsureVisible(static_cast<long>(row));
				break;
			}
		}
	}

	// The selected name, empty without a selection.
	std::string Selected() const {
		long row = GetFirstSelected();
		return row >= 0 && static_cast<size_t>(row) < shown.size() ? names[shown[row]] : std::string();
	}

protected:
	wxString OnGetItemText(long item, long WXUNUSED(column)) const override { return wxString::FromUTF8(names[shown[item]]); }

private:
	// A copy: the actor can be loaded again while the dialog is open.
	std::vector<std::string> names;
	std::vector<std::string> lowerNames;
	std::vector<size_t> shown; // indices into names
};

} // namespace

bool LeveledListPreviewer::LoadAnimationActor(bool& pending) {
	pending = false;
	lldata::LeveledListData::RaceAnimationFiles files;
	fsmp::ActorInfo info;

	if (!currentHeadNpc.first.empty()) {
		const std::string npcText = lldata::NpcKeyText(currentHeadNpc);
		const lldata::NPCEntry* npc = data.FindNpc(currentHeadNpc);
		if (!npc) {
			// NPC records are loaded together with the first ESP.
			pending = data.GetNPCs().empty();
			if (!pending)
				wxLogError("LeveledListPreviewer: Actor: NPC '%s' not found", npcText);
			actorAnim_.ClearActor();
			return false;
		}

		auto race = data.GetEffectiveNpcRace(currentHeadNpc);
		files = data.GetRaceAnimationFiles(race.formId, npc->isFemale);
		if (files.skeletonNif.empty()) {
			wxLogError("LeveledListPreviewer: Actor: race '%s' of NPC '%s' defines no %s skeleton (ANAM)", race.editorId, npcText, npc->isFemale ? "female" : "male");
			actorAnim_.ClearActor();
			return false;
		}
		if (files.behaviorProject.empty())
			wxLogError("LeveledListPreviewer: Actor: race '%s' of NPC '%s' defines no %s behavior graph (MODL); the idle animation is unavailable", race.editorId, npcText, npc->isFemale ? "female" : "male");

		info.npcFormId = npc->formId;
		info.name = npc->fullName;
		cbpcNpcFormId_ = data.EngineFormId(npc->plugin, npc->formId);
		if (cbpcNpcFormId_ == 0)
			wxLogError("LeveledListPreviewer: Actor: NPC '%s' is from '%s', which is not in the game's active load order; CBPC doesn't see the actor", npcText, npc->plugin);
		for (int sex = 0; sex < 2; sex++)
			info.raceSkeleton[sex] = RecordModelPath(data.GetRaceAnimationFiles(race.formId, sex == 1).skeletonNif);
	}
	else {
		cbpcNpcFormId_ = 0;
		// Without an NPC the outfit is shown on the vanilla female body (see
		// LoadBodyMeshes), so the vanilla female actor files drive it.
		files.skeletonNif = "meshes/actors/character/character assets female/skeleton_female.nif";
		files.behaviorProject = "meshes/actors/character/defaultfemale.hkx";
	}

	// Reading the actor's files takes a moment.
	wxBusyCursor wait;
	auto readFile = [this](const std::string& path, std::vector<char>& out) { return data.ReadGameFile(path, out); };

	// FSMP reads its configuration from the loose file in the game's Data folder.
	std::string baseGamePath = Config["GameDataPath"];
	if (!baseGamePath.empty() && baseGamePath.back() != '/' && baseGamePath.back() != '\\')
		baseGamePath += '/';
	std::string configsFile = lldata::LeveledListData::ResolveCaseInsensitive(baseGamePath, "SKSE/Plugins/hdtSkinnedMeshConfigs/configs.xml");
	ActorAnimation::InitialisePhysics(readFile, configsFile);

	// CBPC reads its configs from Data/SKSE/Plugins and the actor's records from the load order.
	if (cbpc::Available()) {
		cbpc::GameData cbpcData;
		for (auto& plugin : data.GetEngineLoadOrder())
			cbpcData.loadOrder.push_back({plugin.name, plugin.light, plugin.index, plugin.lightIndex});
		cbpcData.findForm = [this](uint32_t formId, cbpc::Form& form) { return ToCbpcForm(data.FindEngineRecord(formId), form); };
		cbpcData.findKeyword = [this](const std::string& editorId) { return data.FindEngineKeyword(editorId); };
		const std::string gameFolder = std::filesystem::path(baseGamePath).parent_path().parent_path().string();
		ActorAnimation::InitialiseCbpc(std::move(cbpcData), gameFolder);
	}

	bool loaded = actorAnim_.LoadActor(files.skeletonNif, files.behaviorProject, info, Config["AnimClip"], readFile);
	RestartMovement();
	RefreshClipChoice();
	return loaded;
}

void LeveledListPreviewer::RefreshClipChoice() {
	if (!clipText_ || !clipButton_)
		return;
	clipText_->ChangeValue(wxString::FromUTF8(actorAnim_.ClipName()));
	clipButton_->Enable(!actorAnim_.ClipNames().empty());
}

void LeveledListPreviewer::OnChooseClip(wxCommandEvent& WXUNUSED(event)) {
	if (actorAnim_.ClipNames().empty())
		return;

	wxDialog dialog(this, wxID_ANY, _("Animation"), wxDefaultPosition, wxSize(520, 640), wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
	auto* sizer = new wxBoxSizer(wxVERTICAL);
	auto* search = new wxSearchCtrl(&dialog, wxID_ANY);
	auto* list = new ClipListView(&dialog, actorAnim_.ClipNames());
	sizer->Add(search, 0, wxEXPAND | wxALL, 5);
	sizer->Add(list, 1, wxEXPAND | wxLEFT | wxRIGHT, 5);
	sizer->Add(dialog.CreateStdDialogButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxALL, 5);
	dialog.SetSizer(sizer);
	dialog.Layout();

	// The selection stays while it matches the search text.
	const std::string current = actorAnim_.ClipName();
	search->Bind(wxEVT_TEXT, [&](wxCommandEvent&) {
		const std::string selected = list->Selected();
		list->Filter(std::string(search->GetValue().ToUTF8()), selected.empty() ? current : selected);
	});
	// A click plays the animation; Cancel goes back to the one before.
	const bool wasAnimating = animRunning_;
	list->Bind(wxEVT_LIST_ITEM_SELECTED, [&](wxListEvent&) {
		const std::string name = list->Selected();
		if (!name.empty() && !(actorAnim_.HasClip() && name == actorAnim_.ClipName()))
			PlayClip(name);
	});
	list->Bind(wxEVT_LIST_ITEM_ACTIVATED, [&](wxListEvent&) { dialog.EndModal(wxID_OK); });
	list->Filter({}, current);

	if (dialog.ShowModal() == wxID_OK) {
		if (actorAnim_.HasClip())
			Config.SetValue("AnimClip", actorAnim_.ClipName());
		return;
	}

	if (!current.empty() && !(actorAnim_.HasClip() && actorAnim_.ClipName() == current))
		PlayClip(current);
	if (!wasAnimating && animRunning_ && animToggle_) {
		animToggle_->SetValue(false);
		animRunning_ = false;
		Config.SetValue("AnimEnabled", "false");
		UpdateActorMotion();
	}
}

void LeveledListPreviewer::PlayClip(const std::string& name) {
	wxBusyCursor wait;
	if (!actorAnim_.LoadClip(name))
		SetStatusText(_("The animation can't be played (see log)"));
	else if (!animRunning_ && animToggle_) {
		animToggle_->SetValue(true);
		animRunning_ = true;
		Config.SetValue("AnimEnabled", "true");
		UpdateActorMotion();
	}
	RefreshClipChoice();
}

LeveledListPreviewer::KeyFilter::KeyFilter(LeveledListPreviewer& previewer)
	: previewer_(previewer) {
	wxEvtHandler::AddFilter(this);
}

LeveledListPreviewer::KeyFilter::~KeyFilter() {
	wxEvtHandler::RemoveFilter(this);
}

int LeveledListPreviewer::KeyFilter::FilterEvent(wxEvent& event) {
	const wxEventType type = event.GetEventType();
	if (type != wxEVT_CHAR_HOOK && type != wxEVT_KEY_DOWN && type != wxEVT_KEY_UP)
		return Event_Skip;
	// Dialogs and the program's other windows keep their keys.
	auto* window = dynamic_cast<wxWindow*>(event.GetEventObject());
	if (!window || wxGetTopLevelParent(window) != &previewer_)
		return Event_Skip;
	return previewer_.ShortcutKey(static_cast<wxKeyEvent&>(event)) ? Event_Processed : Event_Skip;
}

bool LeveledListPreviewer::ShortcutKey(const wxKeyEvent& event) {
	const int key = event.GetKeyCode();
	// A release belongs to its key press, wherever the focus went since.
	if (event.GetEventType() == wxEVT_KEY_UP) {
		if (movementKeys_ & MovementKeyBitOf(key))
			return MovementKey(key, false);
		if (!key || key != heldDisplayKey_)
			return false;
		heldDisplayKey_ = 0;
		SwitchDisplay(key);
		return true;
	}

	// A drop-down list handles some keys before their wxEVT_KEY_DOWN, so
	// wxEVT_CHAR_HOOK counts as a key press too.
	if (event.AltDown() || IsTextField(wxWindow::FindFocus()))
		return false;
	if (MovementKey(key, true))
		return true;
	if (event.GetModifiers() != wxMOD_NONE || !IsDisplayKey(key))
		return false;
	heldDisplayKey_ = key;
	return true;
}

bool LeveledListPreviewer::IsDisplayKey(int keyCode) {
	switch (keyCode) {
		case 'T':
		case 'U':
		case 'B':
		case 'F':
		case 'H':
		case 'C': return true;
		default: return false;
	}
}

void LeveledListPreviewer::SwitchDisplay(int keyCode) {
	int menuId = 0;
	switch (keyCode) {
		case 'T': ToggleTextures(); return;
		case 'U': menuId = ID_ToggleUntextured; break;
		case 'B': menuId = ID_ToggleBody; break;
		case 'F': menuId = ID_ToggleWireframe; break;
		case 'H': menuId = ID_ToggleShadows; break;
		case 'C': menuId = ID_ToggleContactShadows; break;
		default: return;
	}
	wxMenuBar* menuBar = GetMenuBar();
	if (!menuBar || !menuBar->IsEnabled(menuId))
		return;
	const bool newState = !menuBar->IsChecked(menuId);
	menuBar->Check(menuId, newState);
	wxCommandEvent event(wxEVT_MENU, menuId);
	event.SetInt(newState ? 1 : 0);
	GetEventHandler()->ProcessEvent(event);
}

bool LeveledListPreviewer::MovementKey(int keyCode, bool down) {
	const uint8_t key = MovementKeyBitOf(keyCode);
	if (!key)
		return false;
	// Held keys repeat their key-down events.
	const uint8_t keys = down ? (movementKeys_ | key) : (movementKeys_ & ~key);
	if (keys == movementKeys_)
		return true;
	movementKeys_ = keys;

	if (key == MoveJump) {
		if (down)
			Jump();
		else
			Land();
	}
	// In the air the jump goes on; landing returns to the held keys.
	else if (!jumping_)
		MoveOnGround();
	if (!animRunning_)
		SetStatusText(_("Movement keys play their animations while Animation is on"));
	return true;
}

void LeveledListPreviewer::ReleaseMovementKeys() {
	heldDisplayKey_ = 0;
	if (!movementKeys_)
		return;
	movementKeys_ = 0;
	if (jumping_)
		Land();
	else
		MoveOnGround();
}

void LeveledListPreviewer::MoveOnGround() {
	const uint8_t ground = GroundOf(movementKeys_);
	if (ground == ground_)
		return;
	// Starting or stopping to move, starting or stopping to sneak, else another direction.
	float blend = kBlendDirection;
	bool sync = true;
	if (Moving(ground) != Moving(ground_)) {
		blend = Moving(ground) ? kBlendMoveStart : kBlendMoveStop;
		sync = false;
	}
	else if ((ground & MoveSneak) != (ground_ & MoveSneak))
		blend = kBlendSneak;
	ground_ = ground;

	const std::string clip = GroundClip(ground);
	if (clip.empty())
		actorAnim_.PlaySequence({}, true, blend);
	else
		actorAnim_.PlaySequence({{clip, blend, sync}}, true, 0.0f);
}

void LeveledListPreviewer::Jump() {
	jumping_ = true;
	const auto clips = JumpClips(ground_);
	actorAnim_.PlaySequence({{clips[0], kBlendJumpStart, false}, {clips[1], kBlendJumpFall, false}}, true, 0.0f);
}

void LeveledListPreviewer::Land() {
	jumping_ = false;
	const auto clips = JumpClips(ground_);
	ground_ = GroundOf(movementKeys_);
	const std::string clip = GroundClip(ground_);
	std::vector<ActorAnimation::SequenceStep> steps{{clips[2], kBlendJumpLand, false}};
	if (!clip.empty())
		steps.push_back({clip, kBlendJumpLandEnd, false});
	actorAnim_.PlaySequence(steps, !clip.empty(), kBlendJumpLandEnd);
}

void LeveledListPreviewer::RestartMovement() {
	const std::string clip = jumping_ ? JumpClips(ground_)[1] : GroundClip(ground_);
	if (!clip.empty())
		actorAnim_.PlaySequence({{clip, 0.0f, false}}, true, 0.0f);
}

void LeveledListPreviewer::OnTogglePause(wxCommandEvent& event) {
	actorAnim_.SetPaused(event.IsChecked());
}

void LeveledListPreviewer::UpdateActorMotion() {
	const bool running = animRunning_ || smpRunning_ || cbpcRunning_;
	if (running && !actorMotion_) {
		// The first frame starts from OnActorIdle.
		actorMotion_ = true;
		animLastTick_ = std::chrono::steady_clock::now();
		actorFrameTime_ = animLastTick_;
	}
	else if (!running && actorMotion_) {
		actorMotion_ = false;
		actorTimer_.Stop();
		if (canvas && context)
			canvas->SetCurrent(*context);
		actorAnim_.QueueRestPoseUpload([this](const std::string& name) { return gls.GetMesh(name); });
		gls.RenderOneFrame();
	}

	std::vector<wxString> active;
	if (animRunning_)
		active.push_back(_("Animation"));
	if (smpRunning_)
		active.push_back(_("SMP physics"));
	if (cbpcRunning_)
		active.push_back(_("CBPC physics"));
	if (active.empty()) {
		SetStatusText(_("Animation and physics stopped"));
		return;
	}
	wxString text = active[0];
	for (size_t i = 1; i < active.size(); i++)
		text += (i + 1 == active.size() ? _(" and ") : wxString(", ")) + active[i];
	SetStatusText(wxString::Format(_("%s active"), text));
}

void LeveledListPreviewer::OnToggleSmp(wxCommandEvent& event) {
	Config.SetValue("SmpEnabled", event.IsChecked() ? "true" : "false");
	smpRunning_ = event.IsChecked();
	UpdateActorMotion();
}

void LeveledListPreviewer::OnToggleCbpc(wxCommandEvent& event) {
	Config.SetValue("CbpcEnabled", event.IsChecked() ? "true" : "false");
	cbpcRunning_ = event.IsChecked();
	UpdateActorMotion();
}

void LeveledListPreviewer::OnToggleAnim(wxCommandEvent& event) {
	Config.SetValue("AnimEnabled", event.IsChecked() ? "true" : "false");
	animRunning_ = event.IsChecked();
	UpdateActorMotion();
}

void LeveledListPreviewer::OnActorIdle(wxIdleEvent& event) {
	event.Skip();
	ApplySearches();
	if (!actorMotion_ || actorTimer_.IsRunning())
		return;

	// A frame only starts when nothing else is waiting, so clicks and repaints
	// never wait for the actor. The timer keeps frames from coming faster
	// than the frame interval.
	auto wait = std::chrono::ceil<std::chrono::milliseconds>(kActorFrameInterval - (std::chrono::steady_clock::now() - actorFrameTime_));
	if (wait.count() > 0) {
		actorTimer_.StartOnce(static_cast<int>(wait.count()));
		return;
	}
	ActorFrame();
	event.RequestMore();
}

void LeveledListPreviewer::OnActorTimer(wxTimerEvent& WXUNUSED(event)) {
	ActorFrame();
}

void LeveledListPreviewer::ActorFrame() {
	actorFrameTime_ = std::chrono::steady_clock::now();
	if (!actorMotion_ || isLoadingESP_)
		return;

	auto getMesh = [this](const std::string& name) { return gls.GetMesh(name); };
	if (canvas && context)
		canvas->SetCurrent(*context);

	if (animActorDirty_ || animActorNpc_ != currentHeadNpc) {
		bool pending = false;
		bool ok = LoadAnimationActor(pending);
		if (!pending) {
			animActorDirty_ = false;
			animActorNpc_ = currentHeadNpc;
			if (!ok) {
				actorAnim_.QueueRestPoseUpload(getMesh);
				gls.RenderOneFrame();
				SetStatusText(_("The actor can't be set up (see log)"));
			}
			else if (animRunning_ && !actorAnim_.HasClip())
				SetStatusText(_("Animation unavailable for this actor (see log)"));
		}
		animLastTick_ = std::chrono::steady_clock::now();
	}
	if (!actorAnim_.IsLoaded())
		return;

	// CBPC sees the NPC with the weight the body is shown with.
	if (cbpcNpcFormId_)
		actorAnim_.SetCbpcActor(cbpc::ActorInfo{cbpcNpcFormId_, useHighWeight ? 100.0f : 0.0f});
	else
		actorAnim_.SetCbpcActor(std::nullopt);

	// Setting the actor up again (other models or switches) takes a moment.
	std::optional<wxBusyCursor> busy;
	if (actorAnim_.NeedsSetup(animRunning_, smpRunning_, cbpcRunning_, getMesh))
		busy.emplace();

	auto now = std::chrono::steady_clock::now();
	float dt = std::chrono::duration<float>(now - animLastTick_).count();
	animLastTick_ = now;

	actorAnim_.Update(dt, animRunning_, smpRunning_, cbpcRunning_, getMesh);
	gls.RenderOneFrame();
	actorAnim_.RestoreRestPose();
}

// ---------------------------------------------------------------------------
// LLPreviewCanvas
// ---------------------------------------------------------------------------

wxBEGIN_EVENT_TABLE(LLPreviewCanvas, wxGLCanvas)
	EVT_MOTION(LLPreviewCanvas::OnMotion)
	EVT_MOUSEWHEEL(LLPreviewCanvas::OnMouseWheel)
	EVT_PAINT(LLPreviewCanvas::OnPaint)
	EVT_SIZE(LLPreviewCanvas::OnResized)
wxEND_EVENT_TABLE()

LLPreviewCanvas::LLPreviewCanvas(LeveledListPreviewer* pw, wxWindow* parent, const wxGLAttributes& attribs)
	: wxGLCanvas(parent, attribs, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxFULL_REPAINT_ON_RESIZE)
	, previewer(pw) {}

void LLPreviewCanvas::OnPaint(wxPaintEvent& WXUNUSED(event)) {
	if (firstPaint) {
		firstPaint = false;
		previewer->OnShown();
	}
	previewer->Render();
}

void LLPreviewCanvas::OnMotion(wxMouseEvent& event) {
	// Ends typing in a text field. A list keeps the focus for its arrow keys;
	// the shortcut keys work with any focus.
	const wxWindow* focused = FindFocus();
	if (previewer->IsActive() && (!focused || IsTextField(focused)))
		SetFocus();

	auto delta = event.GetPosition() - lastMousePosition;

	if (event.LeftIsDown())
		previewer->LeftDrag(delta.x, delta.y);
	else if (event.MiddleIsDown()) {
		if (wxGetKeyState(WXK_SHIFT))
			previewer->MouseWheel(delta.y);
		else
			previewer->LeftDrag(delta.x, delta.y);
	}
	else if (event.RightIsDown()) {
		if (wxGetKeyState(WXK_SHIFT))
			previewer->LeftDrag(delta.x, delta.y);
		else
			previewer->RightDrag(delta.x, delta.y);
	}
	else
		previewer->TrackMouse(event.GetX(), event.GetY());

	lastMousePosition = event.GetPosition();
}

void LLPreviewCanvas::OnMouseWheel(wxMouseEvent& event) {
	previewer->MouseWheel(event.GetWheelRotation());
}

void LLPreviewCanvas::OnResized(wxSizeEvent& event) {
	previewer->Resized(event.GetSize().GetWidth(), event.GetSize().GetHeight());
}
