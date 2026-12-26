/*
 * LeveledListPreviewer — 3D outfit and NPC browser for the active load order.
 *
 * Loads the load order (optionally with a generated leveled list ESP on top),
 * shows outfit list (filterable by level/name), and renders selected outfit
 * armor pieces in a GLSurface viewport.
 */

#pragma once

#include "../components/ActorAnimation.h"
#include "../components/GameSky.h"
#include "../components/LeveledListData.h"
#include "../components/PlacementPlan.h"
#include "../components/PlanOrder.h"
#include "../components/SliderPresets.h"
#include "../components/WornPartitions.h"
#include "../files/TriFile.h"
#include "../render/GLSurface.h"
#include "../render/GameLighting.h"
#include "../utils/ConfigurationManager.h"

#include <array>
#include <chrono>
#include <memory>
#include <map>
#include <optional>
#include <set>
#include <wx/combobox.h>
#include <wx/eventfilter.h>
#include <wx/fswatcher.h>
#include <wx/listctrl.h>
#include <wx/notebook.h>
#include <wx/spinctrl.h>
#include <wx/splitter.h>
#include <wx/srchctrl.h>
#include <wx/textcompleter.h>
#include <wx/timer.h>
#include <wx/treectrl.h>
#include <wx/wx.h>

class BodySlideApp;
class LLPreviewCanvas;

wxDECLARE_EVENT(wxEVT_LEVELEDLIST_CLOSED, wxCommandEvent);

extern ConfigurationManager Config;

class LeveledListPreviewer : public wxFrame {
	wxEvtHandler* eventHandler = nullptr;
	LLPreviewCanvas* canvas = nullptr;
	std::unique_ptr<wxGLContext> context;

	GLSurface gls;
	GameLighting lighting_; // the sun, its shadow and the sky light on the shown meshes
	std::unordered_map<std::string, GLMaterial*> shapeMaterials;
	// Shapes of outfit and wig pieces hidden by default, see IsShapeShownByDefault().
	std::set<std::string> untexturedShapes;	   // no shader or no diffuse texture path; the untextured-meshes toggle shows them
	std::set<std::string> undrawnShapes_;	   // not drawn by the game: partitions outside the ARMA's slots, Hidden flag
	std::vector<std::string> bodyShapeNames;   // shapes loaded as body base layer
	std::vector<std::string> outfitShapeNames; // shapes loaded as outfit pieces
	std::vector<std::string> headShapeNames;   // shapes loaded as NPC head layer
	bool showUntextured = false;
	bool showBody = true;

	// Mesh list overlay: floating panel over the GL canvas listing loaded shapes
	wxScrolledWindow* meshOverlayPanel = nullptr;
	std::unordered_map<std::string, wxCheckBox*> meshCheckboxes; // shapeName → checkbox
	std::unordered_map<std::string, std::string> shapeNifSource; // shapeName → source NIF path
	std::unordered_map<std::string, std::string> shapeArmoName;	 // shapeName → ARMO display name
	// shapeName → ARMO BOD2 slot list (e.g. {31} for hair, {32} for body).
	// Used by ApplyRaceBodyPartVisibility to hide race body parts / hair only
	// when a currently-visible outfit shape's piece actually claims that slot.
	// Mirrors `OutfitPiece.bodySlots` for each loaded shape of the piece.
	std::unordered_map<std::string, std::vector<int>> shapeArmoBodySlots;
	// Resolved texture file paths (slot 0 = diffuse, ..., 9 = MAX) per shape,
	// captured from BSShaderTextureSet + BGSM/BGEM + ESP TXST overrides at the
	// moment AddNifShapeTextures built the GLMaterial. Used by
	// ReconcileBodyAndOutfitShapes to retarget the race-skin textures onto
	// outfit-bundled body shapes when the outfit's NIF would otherwise use
	// vanilla / wrong textures.
	std::unordered_map<std::string, std::vector<std::string>> shapeTexFiles;
	std::set<std::string> expandedNifGroups; // NIF paths currently expanded in overlay

	// "Use Any" variant groups: only one variant per group is shown at a time.
	// Groups form a tree: a group whose parent gate is not currently active
	// is itself dormant. `UseAnyVariant::shapeNames` only lists the shapes
	// whose deepest gate is THIS variant — visibility evaluation walks the
	// full path stored on each piece so nested gates AND together.
	struct UseAnyVariant {
		int variantIdx = -1;				 // original variant index from ESP
		std::string label;					 // display name for this variant
		std::vector<std::string> shapeNames; // shapes whose deepest gate is this variant
		bool resolved = true;				 // mirrors OutfitVariantInfo::resolved
		std::string diagnostic;				 // populated when !resolved (FormID + decoded plugin slot)
	};
	struct UseAnyGroup {
		int groupId = -1;
		std::string label;		   // source LVLI editor id (from OutfitEntry::useAnyGroupNames)
		int parentGroupId = -1;	   // outer gate this group depends on (-1 = top-level)
		int parentVariantIdx = -1; // variant index in the parent group that activates this group
		std::vector<UseAnyVariant> variants;
		int activeIndex = 0; // which variant is currently shown
	};
	std::vector<UseAnyGroup> useAnyGroups_;
	// Shape name → full gating path (list of (groupId, variantIdx)). Empty path
	// means the shape is unconditional.
	std::unordered_map<std::string, std::vector<std::pair<int, int>>> shapeUseAnyPath_;

	// Per (groupId, variantIdx) record of NIF paths the loader couldn't find
	// on disk for pieces gated by this variant. Used by the variant tooltip
	// to explain "the piece resolved but its mesh file is missing" cases —
	// distinct from "the ARMO didn't resolve in cache". Cleared per outfit
	// load alongside useAnyGroups_.
	std::map<std::pair<int, int>, std::set<std::string>> variantNifLoadFailures_;

	// Body part tracking: shape name → set of NIF partition body part IDs
	// (e.g. 32=SBP_32_BODY, 33=SBP_33_HANDS, 37=SBP_37_FEET)
	std::unordered_map<std::string, std::set<uint16_t>> bodyShapePartMap;

	// The partitions of the shapes with a BSDismemberSkinInstance (outfit, wig,
	// body and head). Shapes with a plain NiSkinInstance have no entry.
	struct DismemberParts {
		std::vector<uint16_t> ids;	// partition → its id
		std::vector<int> triParts;	// triangle → its partition, -1 for none
		std::vector<bool> hidden;	// partition → its triangles aren't drawn
		std::string loggedReasons; // wornparts::Drawn::reasons logged last
	};
	std::unordered_map<std::string, DismemberParts> dismemberParts_;
	// The addons of the loaded outfit and wig pieces with their shapes.
	struct LoadedAddon {
		wornparts::Addon addon;
		std::vector<std::string> shapes;
		std::vector<std::pair<int, int>> useAnyPath;
		bool hair = false;	 // a hair piece (wigShapes_)
		bool npcWig = false; // of the wig layer
	};
	std::vector<LoadedAddon> loadedAddons_;
	// The shapes of worn pieces of which other worn pieces hide every partition (ApplyWornPartitions).
	std::set<std::string> coveredShapes_;
	// The slots of the addons shown right now, as a mask (ApplyWornPartitions).
	uint32_t shownAddonSlots_ = 0;

	// Skin-tint marker: shape name → true if the shape's BSLightingShaderProperty
	// has Skin Tint enabled (bslspShaderType == BSLSP_SKINTINT). The game engine
	// intercepts these shapes and forces the NPC's NAM1 skin textures + QNAM tint
	// onto them; non-skin-tinted shapes keep their NIF-embedded BSShaderTextureSet.
	std::unordered_map<std::string, bool> shapeIsSkinTinted;

	// Slot the body-chain NIF was loaded for (32=body, 33=hands, 37=feet).
	// Outfit shapes are not in this map — their slot is derived from their
	// dismember partition at retexture time.
	std::unordered_map<std::string, int> bodyShapeSourceSlot;

	// UI controls
	wxSplitterWindow* splitter = nullptr;
	wxSearchCtrl* searchCtrl = nullptr;
	wxSpinCtrl* levelMinSpin = nullptr;
	wxSpinCtrl* levelMaxSpin = nullptr;
	wxTextCtrl* headCtrl = nullptr;		   // NPC head selector (with autocomplete)
	wxComboBox* presetCombo = nullptr;	   // BodySlide preset selector
	wxCheckBox* highWeightCheck = nullptr; // high (_1) vs low (_0) weight
	// The selection boxes, stacked: NPCs | (Outfits | Wigs).
	wxSplitterWindow* listSplitter_ = nullptr;
	wxSplitterWindow* listSplitter2_ = nullptr;
	// Outfits box: a "(Default outfit)" node, then the LVLI/OTFT outfits by
	// plugin; the selected outfit expands into a variant gate tree mirroring
	// the leveled-list hierarchy of that outfit.
	wxTreeCtrl* outfitList = nullptr;
	wxSizer* outfitsHeader_ = nullptr; // the browser's search and level filter
	// The Placement Plan in the Outfits box: plugins → their Outfits (a
	// selected Outfit expands into its variants), and the facts of the
	// selected node.
	wxPanel* planPanel_ = nullptr;
	wxSearchCtrl* planSearch_ = nullptr;
	wxCheckBox* planVanillaCheck_ = nullptr; // shows what the selected Outfit replaces
	wxChoice* planOrderChoice_ = nullptr;	 // its items are placement::PluginOrder's values
	wxSplitterWindow* planSplitter_ = nullptr; // planTree_ | planFacts_
	wxTreeCtrl* planTree_ = nullptr;
	wxTextCtrl* planFacts_ = nullptr;
	// NPCs box, sorted by displayName.
	wxTreeCtrl* npcList = nullptr;
	wxSearchCtrl* npcSearchCtrl = nullptr;
	wxButton* bodyTexturesBtn_ = nullptr;
	// Wigs box: "(Default wig)", "(No wig)", the wigs and the wig lists (a list
	// expands into its wigs).
	wxSearchCtrl* wigSearchCtrl_ = nullptr;
	wxTreeCtrl* wigList_ = nullptr;
	// Saves the shown outfit and wig as the default outfit of the NPC (or of all listed NPCs).
	wxButton* saveOutfitBtn_ = nullptr;
	wxCheckBox* saveAllListedCheck_ = nullptr;
	wxChoice* npcPluginChoice_ = nullptr;		 // filter: the plugin that defines the NPCs
	std::vector<std::string> npcPluginChoices_; // plugin per choice item; empty = all plugins
	wxCheckBox* npcHumanoidOnlyCheck = nullptr;
	wxCheckBox* npcFemaleOnlyCheck = nullptr;
	uint8_t pendingSearches_ = 0; // SearchedList bits: lists whose search text changed (SearchSoon)
	std::vector<size_t> filteredNpcIndices; // indices into data.GetNPCs()

	// Data
	lldata::LeveledListData data;
	const lldata::OutfitEntry* currentOutfit = nullptr;
	std::vector<const lldata::OutfitEntry*> filteredOutfits;
	wxString lastESPDirectory;
	std::string lastESPFilepath;
	std::unique_ptr<wxFileSystemWatcher> fsWatcher;
	// Re-entry guard: wxFileSystemWatcher can fire multiple events for a single
	// ESP rewrite, and wxLog::FlushActive() inside LoadOutfitMeshes pumps the
	// event loop. Without this guard a queued CallAfter could re-enter
	// LoadESPFile while LoadOutfitMeshes is still using the old OutfitEntry,
	// corrupting body/outfit shape state and hiding hands/feet.
	bool isLoadingESP_ = false;
	bool reloadPending_ = false;

	// NPC head
	std::unordered_map<std::string, size_t> npcByDisplay; // displayName → index in data.GetNPCs()
	lldata::NpcKey currentHeadNpc; // empty plugin = no NPC

	bool useHighWeight = true; // true = _1 (high), false = _0 (low)

	// Preset morphing via .tri files
	// Game verts (from built game NIF) — base for morph computation and reset
	std::unordered_map<std::string, std::vector<nifly::Vector3>> bodyGameVerts;
	std::string currentPresetName;

	// .tri file cache: NIF relative path → loaded TriFile
	std::unordered_map<std::string, TriFile> triFileCache_;

	// Per-slot NPC skin textures (body / hands / feet), resolved via NPC→race chain
	// with ARMA-race filtering. Empty entries mean "no override — use NIF default".
	lldata::LeveledListData::BodyPartTextures npcBodyPartTextures{};
	bool hasNpcSkinTextures = false;
	// Texture sets the body texture editor previews on the current NPC instead of its own.
	std::optional<lldata::LeveledListData::BodyPartTextures> skinPreview_;
	// Head textures the body texture editor previews: texture path as a TXST stores it, in lower case → new path.
	std::map<std::string, std::string> headPreview_;
	// The outfit the Outfits box selects; null: the NPC's default outfit.
	const lldata::OutfitEntry* selectedOutfit_ = nullptr;
	// MoLLi's Placement Plan, read from the folder in LLPreviewer/PlacementsDir.
	// While one is loaded it takes the outfit browser's place in the Outfits box.
	placement::Plan plan_;
	bool planShown_ = false;
	// The plan Outfit shown last, built from the load order's records of its
	// Parts; selectedOutfit_ and currentOutfit may point at it.
	std::unique_ptr<lldata::OutfitEntry> planEntry_;
	// [plugin][outfit] of plan_ → that Outfit's Parts the load order doesn't have (empty: none)
	std::vector<std::vector<std::string>> planMissingParts_;
	// The plan's plugins' installation dates, read while they are sorted by them.
	placement::InstallDates installDates_;
	// Showing an outfit handles pending events (wxLog::FlushActive()); stepping to
	// another one meanwhile would free the one being loaded.
	bool showingOutfit_ = false;
	// While the lists are filled after loading, selecting in them only sets the selection.
	bool restoringSelection_ = false;
	// Body shape → its shader has Model_Space_Normals.
	std::unordered_map<std::string, bool> bodyShapeModelSpace_;
	// The actor sex the outfit's pieces were loaded for (ShowsMaleActor()).
	bool outfitShownMale_ = false;

	// QNAM face tint (sRGB). Applied as a per-vertex color multiplier on skin shapes
	// so the body/hands/feet/head get the NPC's complexion without touching shaders.
	bool hasNpcTint = false;
	float npcTintR = 1.0f;
	float npcTintG = 1.0f;
	float npcTintB = 1.0f;

	// Outfit piece preset morphing via .tri files
	std::unordered_map<std::string, std::vector<nifly::Vector3>> outfitGameVerts; // displayName → game verts
	// displayName → original NIF shape name (for .tri morph lookup; strips formId prefix)
	std::unordered_map<std::string, std::string> outfitShapeNifName_;

	// Head preset morphing via .tri files. Keeps body and head necks aligned
	// when a BodySlide preset is applied: morphs whose name matches a slider
	// in the active preset are applied to the head shape's neck/upper-body
	// vertices. Heads typically only ship a small subset of slider morphs
	// (neck/shoulders); morphs the head .tri doesn't carry are silently
	// skipped, matching how the in-game BodySlide build pipeline behaves.
	std::unordered_map<std::string, std::vector<nifly::Vector3>> headGameVerts; // displayName ("_head_<shape>") → game verts
	std::unordered_map<std::string, std::string> headShapeNifName_;				 // displayName → original NIF shape name
	std::set<std::string> headFaceShapes_;										 // head shapes with the FaceTint shader (the head's skin)

	// The displayed actor in motion: idle animation, FSMP and CBPC physics,
	// each switched by its checkbox. Frames run while one is on, each one once
	// the event loop is idle (OnActorIdle), so input and repaints come first.
	ActorAnimation actorAnim_;
	wxTimer actorTimer_;
	bool actorMotion_ = false;
	std::chrono::steady_clock::time_point actorFrameTime_; // start of the last frame
	// Sees the key events of the window's controls before they do, so that the
	// shortcut keys work wherever the focus is (ShortcutKey).
	class KeyFilter : public wxEventFilter {
	public:
		explicit KeyFilter(LeveledListPreviewer& previewer);
		~KeyFilter() override;
		int FilterEvent(wxEvent& event) override;

	private:
		LeveledListPreviewer& previewer_;
	};
	KeyFilter keyFilter_{*this};
	int heldDisplayKey_ = 0;							   // display key that switches when it is released (ShortcutKey)
	uint8_t movementKeys_ = 0;							   // held movement keys (MovementKey)
	uint8_t ground_ = 0;								   // what the keys make the actor do on the ground
	bool jumping_ = false;
	wxCheckBox* smpToggle_ = nullptr;
	wxCheckBox* cbpcToggle_ = nullptr;
	wxCheckBox* animToggle_ = nullptr;
	wxTextCtrl* clipText_ = nullptr;
	wxButton* clipButton_ = nullptr;
	wxCheckBox* pauseToggle_ = nullptr;
	bool smpRunning_ = false;
	bool cbpcRunning_ = false;
	bool animRunning_ = false;
	uint32_t cbpcNpcFormId_ = 0; // the shown NPC's FormID in the game's load order, 0 without one
	// The outdoor light the actor is shown in (UpdateSun): the weather, the
	// climate and Sky Sync's settings, read with the plugins (LoadGameSky).
	wxSlider* sunTimeSlider_ = nullptr; // minutes after midnight
	wxStaticText* sunTimeText_ = nullptr;
	wxChoice* facingChoice_ = nullptr; // the actor's facing, in steps of 45 degrees from north
	bool skyLoaded_ = false;
	gamesky::Weather weather_;
	gamesky::ClimateTiming climateTiming_;
	gamesky::SkySyncSettings skySync_;
	communityshaders::ScreenSpaceShadowsSettings screenSpaceShadows_;
	// Actor the skeleton and clip were loaded for (currentHeadNpc at load
	// time) and a flag forcing a reload after the plugin data changed.
	lldata::NpcKey animActorNpc_;
	bool animActorDirty_ = true;
	std::chrono::steady_clock::time_point animLastTick_;
	// Race skin shape → whether a shown outfit shape covers its slot
	// (ApplyRaceBodyPartVisibility). The actor doesn't wear covered skin.
	std::unordered_map<std::string, bool> raceBodyShapeCovered_;

	// The head shapes that are hair (LoadHeadMesh) and whether a shown piece
	// covers them right now (ApplyRaceBodyPartVisibility).
	std::set<std::string> headHairShapes_;
	std::unordered_map<std::string, bool> hairShapeCovered_;
	// The meshes of the loaded hair pieces (wigs among them): the current outfit's and the wig layer's.
	std::set<std::string> wigShapes_;
	// The wig layer: a wig the NPC wears besides the outfit on display (LoadNpcWig).
	std::vector<std::string> npcWigShapeNames_; // its meshes
	std::set<int> npcWigSlots_;					// biped slots of its ARMO
	bool npcWigCovered_ = false;				// a shown outfit shape uses one of these slots
	// The wig the Wigs box chooses for the NPC, remembered per NPC: its default
	// wig, no wig, or a wig or wig list, which replaces the wigs of the outfit
	// on display.
	enum class WigMode { Default, None, Chosen };
	WigMode npcWigMode_ = WigMode::Default;
	lldata::FormId npcWigRecord_ = 0;					// Chosen: the wig ARMO or the wig list LVLI
	lldata::FormId npcWigShown_ = 0;					// Chosen: the wig ARMO shown (of a list: one of its armors)
	std::optional<lldata::OutfitEntry> npcWigSource_; // Chosen: an outfit of npcWigShown_, the layer's pieces
	// The wig of the NPC's default outfit (UpdateNpcDefaultWig): the first wig
	// on the first variant of each gate, worn with other outfits (WigMode::Default).
	struct WigOption {
		lldata::FormId formId = 0; // the wig's ARMO
		std::string label;
		std::vector<std::pair<int, int>> path; // its Use Any path in the default outfit
	};
	std::optional<WigOption> npcDefaultWig_;
	const lldata::OutfitEntry* npcDefaultOutfit_ = nullptr; // the NPC's default outfit
	lldata::NpcKey npcDefaultWigNpc_;						// the NPC npcDefaultWig_ was found for
	bool npcDefaultWigDirty_ = true;						// plugin data changed since
	std::unordered_map<std::string, float> hairShareCache_;		 // NIF path → HairTintShare
	std::unordered_map<lldata::FormId, float> armoHairShareCache_; // ARMO → ArmoHairShare
	// The wigs and wig lists of the Wigs box (RefreshWigList), found once per load.
	std::vector<lldata::LeveledListData::RecordChoice> wigChoices_;
	bool wigChoicesDirty_ = true;

	// Body slots declared by the current outfit's ARMO records (e.g. 32=body, 33=hands, 37=feet).
	// Used post-load to delete default body shapes whose slots are fully claimed by the outfit.
	std::set<int> outfitDeclaredSlots;

	// Indices (into currentOutfit->pieces) of pieces whose NIFs are already
	// loaded into the GL surface. Outfits with deep "Use Any" trees can expand
	// to thousands of pieces (one per variant of every gate); loading every
	// piece up-front stalls the UI. We load only pieces on the active gate path
	// at outfit-select time and lazy-load others when their variant becomes
	// active. Cleared whenever the outfit changes.
	std::set<size_t> loadedOutfitPieces_;
	// Race-tier-filtered piece indices for the current outfit (subset of
	// currentOutfit->pieces matching the NPC's race). Computed once in
	// LoadOutfitMeshes and reused by the lazy-loader on variant switch.
	std::set<size_t> renderPieceIdx_;

	wxDECLARE_EVENT_TABLE();

public:
	LeveledListPreviewer(wxEvtHandler* handler = nullptr);
	~LeveledListPreviewer();

	void OnShown();
	void OnClose(wxCloseEvent& event);

	// Menu / toolbar actions
	void OnLoadESP(wxCommandEvent& event);
	void OnLoadLoadOrder(wxCommandEvent& event);
	void OnOutputMod(wxCommandEvent& event);
	void OnReloadESP(wxCommandEvent& event);
	void OnFileChanged(wxFileSystemWatcherEvent& event);

	// List and filter events
	void OnSearchChanged(wxCommandEvent& event);
	void OnLevelChanged(wxSpinEvent& event);
	void OnOutfitSelected(wxTreeEvent& event);
	// What selecting ``id`` in the browser's or the plan's tree does.
	void SelectInOutfitsTree(wxTreeCtrl* tree, wxTreeItemId id);
	void OnTreeItemTooltip(wxTreeEvent& event);
	// The Outfits box's tree: the plan's while one is loaded, else the browser's.
	wxTreeCtrl* OutfitsTree() const;

	// Placement Plan
	void OnOpenPlan(wxCommandEvent& event);
	void OnClosePlan(wxCommandEvent& event);
	// Reads the plan in LLPreviewer/PlacementsDir (none: the browser is shown).
	void LoadPlacementPlan();
	void ShowPlanInOutfitsBox(bool show);
	void RefreshPlanTree();
	placement::PluginOrder PlanOrder() const;
	void OnPlanOrderChanged(wxCommandEvent& event);
	// Lists the plan again in the chosen order; the selection and the outfit on display stay.
	void ReorderPlanTree();
	// Limo's staging folder (LLPreviewer/LimoStagingDir), which has the installation dates.
	void OnLimoFolder(wxCommandEvent& event);
	bool ChooseLimoFolder(); // false: cancelled
	// Reads installDates_ if the plugins are sorted by them.
	void ReadInstallDates();
	// Shows the plan's next or previous Outfit, as the tree lists them.
	void StepPlanOutfit(bool forward);
	// Selects the plan Outfit chosen last (LLPreviewer/LastPlanOutfit), else "(Default outfit)".
	void RestorePlanSelection();
	// Drops planEntry_ and everything showing it.
	void ReleasePlanEntry();

	// NPC mode events
	void OnNpcSearchChanged(wxCommandEvent& event);
	void OnNpcSelected(wxTreeEvent& event);
	void OnBodyTextures(wxCommandEvent& event);
	void OnSaveOutfit(wxCommandEvent& event);
	void OnWigSelected(wxTreeEvent& event);
	void OnWigSearchChanged(wxCommandEvent& event);

	// Head NPC and preset events
	void OnHeadEntered(wxCommandEvent& event);
	void OnPresetChanged(wxCommandEvent& event);
	void OnHighWeightChanged(wxCommandEvent& event);

	// GL canvas events
	void Render() { gls.RenderOneFrame(); }
	void Resized(uint32_t w, uint32_t h) { gls.SetSize(w, h); }
	void RightDrag(int dX, int dY);
	void LeftDrag(int dX, int dY);
	void MouseWheel(int dW);
	void TrackMouse(int X, int Y);

	void ToggleTextures() {
		gls.ToggleTextures();
		gls.RenderOneFrame();
	}
	void ToggleWireframe() {
		gls.ToggleWireframe();
		gls.RenderOneFrame();
	}
	void OnToggleUntextured(wxCommandEvent& event);
	void OnToggleBody(wxCommandEvent& event);
	void OnToggleWireframe(wxCommandEvent& event);
	void OnToggleShadows(wxCommandEvent& event);
	void OnToggleContactShadows(wxCommandEvent& event);
	void OnSunTimeChanged(wxCommandEvent& event);
	void OnFacingChanged(wxCommandEvent& event);
	void LoadGameSky();
	void UpdateSun();
	void OnToggleSmp(wxCommandEvent& event);
	void OnToggleCbpc(wxCommandEvent& event);
	void OnToggleAnim(wxCommandEvent& event);
	void OnChooseClip(wxCommandEvent& event);
	void OnTogglePause(wxCommandEvent& event);
	void OnActorTimer(wxTimerEvent& event);
	void OnActorIdle(wxIdleEvent& event);

	// Handles the movement and display keys, wherever the focus is: text
	// fields keep what is typed into them. Returns false for other keys.
	bool ShortcutKey(const wxKeyEvent& event);
	// Display keys: T, U, B, F, H, C.
	static bool IsDisplayKey(int keyCode);
	void SwitchDisplay(int keyCode);
	// Movement keys pressed or released (W, A, S, D, Ctrl to sneak, Space to
	// jump). Returns false for other keys.
	bool MovementKey(int keyCode, bool down);
	void ReleaseMovementKeys();

	friend class LLPreviewCanvas;

private:
	// Loads the load order, with the ESP at `filepath` on top unless it is empty.
	void LoadESPFile(const std::string& filepath);
	// npcBodyPartTextures / hasNpcSkinTextures of the current NPC, with skinPreview_ if set.
	void ResolveNpcSkinTextures();
	// The shown actor is male: the selected NPC is male. Without an NPC the female body is shown.
	bool ShowsMaleActor() const;
	// The model and alternate textures of an outfit piece for the shown actor's sex.
	const std::string& PieceNif(const lldata::OutfitPiece& piece) const;
	const std::vector<lldata::TextureOverride>& PieceTextureOverrides(const lldata::OutfitPiece& piece) const;
	void UpdateBodyTexturesButton();
	// Fills the NPC plugin filter with the plugins that define NPCs.
	void RefreshNpcPluginChoice();
	// Shows headPreview_'s textures on a head shape with the FaceTint shader.
	void ApplyHeadTexturePreview(const std::string& meshName);
	// The Data folder with a trailing separator.
	std::string DataPath() const;
	void RefreshOutfitList();
	void RefreshNpcList();
	enum SearchedList : uint8_t { PlanList = 1, NpcList = 2, OutfitList = 4, WigList = 8 };
	// Lists a search's matches as soon as no more input is waiting, so that
	// letters typed quickly after each other build the list once.
	void SearchSoon(SearchedList list);
	void ApplySearches();
	// Applies an NPC's head + body skin, takes its remembered wig into the
	// Wigs box and, with `showOutfit`, shows the outfit selection on it
	// (ShowOutfitSelection). Shared between OnNpcSelected and OnHeadEntered.
	void SelectNpc(const lldata::NPCEntry& npc, bool showOutfit);
	// Shows the outfit the Outfits box selects (the NPC's default outfit for
	// "(Default outfit)") with the wig the Wigs box chooses.
	void ShowOutfitSelection();
	// Removes the outfit on display (and the wig layer).
	void ClearOutfitMeshes();
	void LoadOutfitMeshes(const lldata::OutfitEntry& outfit);
	// Returns whether the shape has a diffuse texture path, from its NIF or the overrides; the file may be missing.
	bool AddNifShapeTextures(nifly::NifFile* nif, const std::string& shapeName, const std::vector<lldata::TextureOverride>* overrides = nullptr, const std::string& meshName = {});
	bool LoadNifFromPath(const std::string& relativePath, const std::string& prefix = "", int sourceSlot = 0);
	void LoadBodyMeshes();
	void LoadHeadMesh(const lldata::NPCEntry& npc);
	void ClearHeadMeshes();
	// Loads the wig layer for the outfit on display, replacing the one loaded
	// before: the chosen wig (WigMode::Chosen), or the wig of the NPC's
	// default outfit (WigMode::Default) while another outfit is on display.
	void LoadNpcWig();
	void ClearNpcWig();
	// Finds the wig of the selected NPC's default outfit (npcDefaultWig_).
	// Does nothing while the NPC and the plugin data stay the same.
	void UpdateNpcDefaultWig();
	// A piece's model for the shown actor, or a given model of it, is a wig:
	// its Hair Tint shapes hold kWigHairShare of its shaded vertices.
	bool IsWigPiece(const lldata::OutfitPiece& piece);
	bool IsWigModelAt(const lldata::OutfitPiece& piece, const std::string& nifPath);
	// HairTintShare of a model of a piece on the hair slots only (0 for
	// other pieces), read from its NIF (cached by path).
	float ModelHairShare(const lldata::OutfitPiece& piece, const std::string& nifPath);
	// The largest ModelHairShare of an ARMO's models for female or male actors.
	float ArmoHairShare(lldata::FormId armo);
	// An ARMO with a wig model; an item that is such an ARMO or a leveled
	// list whose armors all are (HairSlotListArmors()). With `hairPieces`,
	// models with any Hair Tint shapes count too.
	bool IsWigArmo(lldata::FormId armo);
	bool IsWigItem(lldata::FormId item, bool hairPieces);
	// Finds the wigs and wig lists of the load order (wigChoices_) once per load.
	void EnsureWigChoices();
	// Fills the Wigs box (wigChoices_, filtered by its search) and selects
	// the entry of the NPC's wig (SelectWigListEntry).
	void RefreshWigList();
	void SelectWigListEntry();
	// The wig remembered for the selected NPC → npcWigMode_ / npcWigRecord_ /
	// npcWigShown_, and back.
	void LoadRememberedNpcWig();
	void SaveRememberedNpcWig();
	// Indices into outfit.pieces of the pieces the selected NPC's race shows
	// (the ARMA tier that fits the race, per ARMO).
	std::set<size_t> SelectPiecesForNpcRace(const lldata::OutfitEntry& outfit);
	// Reconcile race-loaded body parts with outfit-bundled body shapes:
	// - Hide race body shapes whose dismember slot is already covered by an outfit shape.
	// - Apply the NPC's WNAM/race skin TXST to outfit body shapes that occupy body slots.
	void ReconcileBodyAndOutfitShapes();
	// Show/hide race-loaded body parts (body, hands, feet) and the NPC hair
	// based on which outfit shapes are CURRENTLY VISIBLE. Decisions follow
	// what is shown — not what the outfit declares — so toggling an outfit
	// piece's shape off via the overlay re-reveals the corresponding race
	// body part (and toggling it back on re-hides it).
	void ApplyRaceBodyPartVisibility();
	// Hides the partitions of the outfit's and the wig's shapes the game
	// doesn't draw: those outside their addon's slots and those of a slot
	// another shown addon with a higher priority has. Part of
	// ApplyRaceBodyPartVisibility, which does the same for the actor's skin and head.
	void ApplyWornPartitions();
	// Reads the partitions of a loaded shape into dismemberParts_.
	void ReadDismemberParts(nifly::NifFile& nif, nifly::NiShape* shape, const std::string& meshName);
	// Draws a shape without the triangles of its hidden partitions, or whole
	// if nothing would be left: then the caller hides the shape, and the user
	// sees all of it when ticking it. Logs the reasons when they change.
	void DrawPartitions(const std::string& meshName, const wornparts::Drawn& drawn);
	// Drops the loaded addons of the outfit or of the wig layer with their shapes' partitions.
	void ForgetAddons(bool npcWig);
	void UpdateHeadVisibility();
	void UpdateActiveSlotsAndVisibility();
	void LoadPresetList();
	void ApplyPresetToBody(const std::string& presetName, bool deferredRender = false);
	void ApplyPresetToOutfit(const std::string& presetName, bool deferredRender = false);
	void ApplyPresetToHead(const std::string& presetName, bool deferredRender = false);
	TriFile* GetOrLoadTriFile(const std::string& nifRelativePath);

	// Mesh overlay helpers
	void RefreshMeshOverlay();
	void SyncMeshOverlayStates();
	void RepositionMeshOverlay();
	void SwitchUseAnyVariant(size_t groupIdx, int newVariantIdx);
	// Activate the given (groupId, variantIdx) and recursively walk up the
	// ancestor chain, activating the parent variant that gates this group at
	// every level. Used by the tree-view variant selector so clicking any
	// node automatically selects the chain that makes that node visible.
	// `descend` true also defaults any sub-groups gated by the newly-active
	// variant to their first variant — matching the user's mental model of
	// "select a parent → first child becomes active".
	void ActivateVariantChain(int groupId, int variantIdx, bool descend);
	// Build (or rebuild) the variant gate subtree under a top-level outfit
	// or NPC node. Reads the currently-loaded outfit's `useAnyGroups_` and
	// `shapeUseAnyPath_` to derive per-variant renderability — variants that
	// resolve to no visible pieces are added as greyed-out items carrying a
	// tooltip explaining why. Removes any pre-existing children first.
	void PopulateVariantSubtree(wxTreeCtrl* tree, wxTreeItemId parent);
	// Walk every shape registered in shapeUseAnyPath_ and set its visibility
	// to AND(every gate in the path is currently selected, the shape is shown
	// by default).
	void ApplyUseAnyVisibility();
	// False for the shapes of worn outfit and wig pieces that stay hidden until
	// the user ticks them in the mesh overlay: untextured ones while the
	// untextured-meshes toggle is off, and those the game doesn't draw or
	// other pieces cover. Code that shows a piece's shapes has to ask this.
	bool IsShapeShownByDefault(const std::string& shapeName) const;
	// True iff every (groupId, variantIdx) in `path` matches the current
	// activeIndex of the corresponding group. Groups whose own parent gate is
	// inactive count as inactive (so a piece is hidden if any ancestor gate is
	// closed, regardless of the local gate's selection).
	bool IsUseAnyPathActive(const std::vector<std::pair<int, int>>& path) const;
	// Like IsUseAnyPathActive, but during initial load (useAnyGroups_ empty)
	// treats every gate's activeIndex as 0 to match the default-variant
	// rendering. Used by LoadOutfitMeshes / EnsurePiecesLoadedForActivePath so
	// the first display only loads pieces on the all-zero gate path.
	bool IsUseAnyPathActiveOrDefault(const std::vector<std::pair<int, int>>& path) const;
	// Walk currentOutfit->pieces and load NIFs for any piece that (a) passes
	// the race-tier filter, (b) is on the active gate path, and (c) hasn't been
	// loaded yet. Called from LoadOutfitMeshes (initial set) and from
	// SwitchUseAnyVariant / ActivateVariantChain (lazy-load on variant switch).
	void EnsurePiecesLoadedForActivePath();
	// Load the NIF for a single outfit piece into the GL surface and register
	// all the per-shape state (textures, partitions, .tri, gate path). The
	// mesh names start with `namePrefix` and are added to `shapeNames`;
	// `loadedCount` counts the shapes added (used for unique shape-name
	// prefixes across pieces). `worn` says when the actor wears the piece.
	void LoadOutfitPieceShapes(const lldata::OutfitPiece& piece, std::vector<std::string>& shapeNames, const std::string& namePrefix, int& loadedCount, ActorAnimation::WornCheck worn);

	std::string FindSkeletonNifPath();

	// Actor motion helpers
	// Starts or stops the actor's frames after a checkbox changed.
	void UpdateActorMotion();
	// One frame of the actor: sets it up if needed, poses, simulates, renders.
	void ActorFrame();
	// Loads skeleton + idle clip for the current actor. Returns false while the
	// plugin data isn't loaded yet (`pending`) or when the actor can't be set up.
	bool LoadAnimationActor(bool& pending);
	// Shows the playing animation and whether there are animations to choose from.
	void RefreshClipChoice();
	// Plays one of the actor's animations and turns the animation on.
	void PlayClip(const std::string& name);
	// The actor following the movement keys with the game's animations and
	// transitions: moving or sneaking on the ground, jumping, landing.
	void MoveOnGround();
	void Jump();
	void Land();
	// Plays what the held movement keys play, without transitions (new actor).
	void RestartMovement();

	enum {
		ID_LoadESP = wxID_HIGHEST + 500,
		ID_ReloadESP,
		ID_ToggleUntextured,
		ID_ToggleBody,
		ID_ToggleWireframe,
		ID_ToggleShadows,
		ID_ToggleContactShadows,
		ID_HeadNPC,
		ID_Preset,
		ID_HighWeight,
		ID_ToggleSmp,
		ID_ToggleCbpc,
		ID_ToggleAnim,
		ID_AnimClip,
		ID_AnimPause,
		ID_ActorTimer,
		ID_NpcList,
		ID_NpcSearch,
		ID_BodyTextures,
		ID_SaveOutfit,
		ID_NpcPlugin,
		ID_LoadOrder,
		ID_OutputMod,
		ID_NpcHumanoidOnly,
		ID_NpcFemaleOnly,
		ID_OpenPlan,
		ID_ClosePlan,
		ID_LimoFolder,
		ID_NextOutfit,
		ID_PreviousOutfit,
	};
};

class LLPreviewCanvas : public wxGLCanvas {
	LeveledListPreviewer* previewer = nullptr;
	bool firstPaint = true;
	wxPoint lastMousePosition;

public:
	LLPreviewCanvas(LeveledListPreviewer* pw, wxWindow* parent, const wxGLAttributes& attribs);

	void OnPaint(wxPaintEvent& event);
	void OnMotion(wxMouseEvent& event);
	void OnMouseWheel(wxMouseEvent& event);
	void OnResized(wxSizeEvent& event);

	wxDECLARE_EVENT_TABLE();
};
