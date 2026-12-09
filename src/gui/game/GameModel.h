#pragma once
#include "gui/interface/Colour.h"
#include "client/User.h"
#include "gui/interface/Point.h"
#include "graphics/RendererSettings.h"
#include "simulation/ChunkWorld.h"
#include "simulation/CustomGOLData.h"
#include "simulation/SimulationSettings.h"
#include "simulation/FrameTime.h"
#include <vector>
#include <deque>
#include <memory>
#include <optional>
#include <functional>
#include <array>

constexpr auto NUM_TOOLINDICES = 4;

class Menu;
class Tool;
class QuickOption;
class Brush;
class GameView;
class Notification;
class GameController;
class SaveInfo;
class SaveFile;
class Simulation;
class Renderer;
class Snapshot;
struct SnapshotDelta;
class GameSave;

namespace http
{
	class ExecVoteRequest;
};

class ToolSelection
{
public:
	enum
	{
		ToolPrimary, ToolSecondary, ToolTertiary
	};
};

struct HistoryEntry
{
	std::unique_ptr<Snapshot> snap;
	std::unique_ptr<SnapshotDelta> delta;

	~HistoryEntry();
};

class GameModel
{

private:
	std::vector<Notification*> notifications;
	std::unique_ptr<GameSave> placeSave;
	std::unique_ptr<GameSave> transformedPlaceSave;
	std::deque<String> consoleLog;
	std::vector<GameView*> observers;

	std::vector<std::unique_ptr<Tool>> tools;

	void SanitizeToolsets();
	void DeselectTool(ByteString identifier);
	void InitTools();

	// [port] Chunked infinite world (v100.2.0, docs/INFINITE-DESIGN.md):
	// the world owns every chunk simulation; `sim` is a non-owning pointer
	// to the focus chunk's simulation (the chunk containing the camera
	// window's centre), refreshed by RefreshFocusSim().
	ChunkWorld world;
	Simulation *sim = nullptr;
	Vec2<int> worldCam = { 0, 0 }; // world cell coords of the frame's top-left cell

	// [port v100.2.5] World mode toggle: infiniteMode (default, the
	// setting "World.InfiniteMode") runs the chunked world above;
	// standard mode runs the classic single 612x384 screen in
	// standardSim, ticked/rendered/saved exactly as upstream. `sim`
	// points at the active simulation in both modes. Switching modes
	// starts the newly selected world fresh (see SetInfiniteMode).
	bool infiniteMode = true;
	std::unique_ptr<Simulation> standardSim;

	// [port] Sim view zoom (v100.2.1, third touch verdict): the pinch
	// zoom applies ONLY to the simulation area. v100.1.4 implemented
	// it in the SDL renderer's whole-screen present transform, so the
	// bottom bar, the tool strip and every menu scaled with the sim.
	// The view now lives here, on the game side of the frame: GameView
	// samples the sim's rendered pixels through it when it blits them
	// into the frame, and GameController::PointTranslate converts
	// pointer points through its exact inverse. UI points (outside
	// the sim rect) are never converted — the two regions meet at the
	// sim rect's edge with no dead band and no overlap. viewPan is the
	// window cell at the visible region's top-left corner, in window
	// (frame) cell coords; the visible region spans XRES/viewZoom x
	// YRES/viewZoom cells.
	float viewZoom = 1.0f;
	Vec2<float> viewPan = { 0.0f, 0.0f };
	bool paused = false;
	int queuedFrames = 0;
	Renderer * ren;
	RendererSettings rendererSettings;
	std::vector<std::unique_ptr<Menu>> menuList;
	std::vector<QuickOption*> quickOptions;
	int activeMenu;
	int currentBrush;
	std::vector<std::unique_ptr<Brush>> brushList;
	struct SaveInfoWrapper
	{
		std::unique_ptr<SaveInfo> saveInfo;
		std::optional<int> queuedVote;
		std::unique_ptr<http::ExecVoteRequest> execVoteRequest;
	};
	SaveInfoWrapper currentSave;
	std::unique_ptr<SaveFile> currentFile;
	Tool *lastTool = nullptr;
	Tool **activeTools = nullptr;
	std::array<Tool *, NUM_TOOLINDICES> decoToolset;
	std::array<Tool *, NUM_TOOLINDICES> regularToolset;
	std::optional<User> currentUser;
	float toolStrength;
	std::deque<HistoryEntry> history;
	std::unique_ptr<Snapshot> historyCurrent;
	unsigned int historyPosition;
	unsigned int undoHistoryLimit;
	bool mouseClickRequired;
	bool includePressure;
	bool perfectCircle = true;
	TempScale temperatureScale;

	size_t activeColourPreset;
	std::vector<ui::Colour> colourPresets;
	bool colourSelector;
	ui::Colour colour;

	int edgeMode;
	float ambientAirTemp;
	float edgePressure;
	float edgeVelocityX;
	float edgeVelocityY;
	float vorticityCoeff;
	int convectionMode;
	int decoSpace;

	String infoTip;
	String toolTip;
	//bool zoomEnabled;
	void notifyRendererChanged();
	void notifySimulationChanged();
	void notifyPausedChanged();
	void notifyDecorationChanged();
	void notifySaveChanged();
	void notifyBrushChanged();
	void notifyMenuListChanged();
	void notifyActiveMenuToolListChanged();
	void notifyActiveToolsChanged();
	void notifyUserChanged();
	void notifyZoomChanged();
	void notifyClipboardChanged();
	void notifyPlaceSaveChanged();
	void notifyTransformedPlaceSaveChanged();
	void notifyColourSelectorColourChanged();
	void notifyColourSelectorVisibilityChanged();
	void notifyColourPresetsChanged();
	void notifyColourActivePresetChanged();
	void notifyNotificationsChanged();
	void notifyLogChanged(String entry);
	void notifyInfoTipChanged();
	void notifyToolTipChanged();
	void notifyQuickOptionsChanged();
	void notifyLastToolChanged();

	void SaveToSimParameters(const GameSave &saveData);

	bool threadedRendering = false;

	GameView *view;

public:
	GameModel(GameView *newView);
	~GameModel();

	void Tick();

	Tool *GetToolByIndex(int index);

	void SetEdgeMode(int edgeMode);
	int GetEdgeMode();
	void SetTemperatureScale(TempScale temperatureScale);
	inline TempScale GetTemperatureScale() const
	{
		return temperatureScale;
	}
	void SetThreadedRendering(bool newThreadedRendering);
	bool GetThreadedRendering() const
	{
		return threadedRendering;
	}
	void SetAmbientAirTemperature(float ambientAirTemp);
	float GetAmbientAirTemperature();
	void SetEdgePressure(float edgePressure);
	float GetEdgePressure();
	void SetEdgeVelocityX(float edgeVelocityX);
	float GetEdgeVelocityX();
	void SetEdgeVelocityY(float edgeVelocityY);
	float GetEdgeVelocityY();
	void SetVorticityCoeff(float vorticityCoeff);
	float GetVorticityCoeff();
	void SetConvectionMode(int convMode);
	int GetConvectionMode();
	void SetDecoSpace(int decoSpace);
	int GetDecoSpace();

	void SetActiveColourPreset(size_t preset);
	size_t GetActiveColourPreset();

	void SetPresetColour(ui::Colour colour);

	std::vector<ui::Colour> GetColourPresets();

	void SetColourSelectorVisibility(bool visibility);
	bool GetColourSelectorVisibility();

	void SetColourSelectorColour(ui::Colour colour);
	ui::Colour GetColourSelectorColour();

	void SetToolTip(String text);
	void SetInfoTip(String text);
	String GetToolTip();
	String GetInfoTip();

	void BuildMenus();
	void BuildBrushList();
	void BuildQuickOptionMenu(GameController * controller);

	const Snapshot *HistoryCurrent() const;
	bool HistoryCanRestore() const;
	void HistoryRestore();
	bool HistoryCanForward() const;
	void HistoryForward();
	void HistoryPush(std::unique_ptr<Snapshot> last);
	unsigned int GetUndoHistoryLimit();
	void SetUndoHistoryLimit(unsigned int undoHistoryLimit_);

	void UpdateQuickOptions();

	Tool * GetActiveTool(int selection);
	void SetActiveTool(int selection, Tool * tool);
	void SetToolStrength(float value);
	float GetToolStrength();
	Tool * GetLastTool();
	void SetLastTool(Tool * newTool);
	Tool *GetToolFromIdentifier(ByteString const &identifier);
	std::optional<int> GetToolIndex(Tool *tool);
	std::vector<Tool *> GetActiveMenuToolList();
	void AllocTool(std::unique_ptr<Tool> tool);
	void AllocElementTool(int element);
	void UpdateElementTool(int element);
	void AllocCustomGolTool(const CustomGOLData &gd);
	void FreeTool(Tool *tool);

	const std::vector<std::unique_ptr<Tool>> &GetTools()
	{
		return tools;
	}

	Brush &GetBrush();
	Brush *GetBrushByID(int i);
	int GetBrushID();
	int GetBrushIndex(const Brush &brush);
	int BrushListSize() const
	{
		return int(brushList.size());
	}
	void SetBrushID(int i);

	void SetVote(int direction);
	SaveInfo *GetSave(); // non-owning
	std::unique_ptr<SaveInfo> TakeSave();
	const SaveFile *GetSaveFile() const;
	std::unique_ptr<SaveFile> TakeSaveFile();
	void SetSave(std::unique_ptr<SaveInfo> newSave, bool invertIncludePressure);
	void SetSaveFile(std::unique_ptr<SaveFile> newSave, bool invertIncludePressure);
	void AddObserver(GameView * observer);

	void SetPaused(bool pauseState);
	bool GetPaused() const;
	void SetDecoration(bool decorationState);
	bool GetDecoration();
	void SetAHeatEnable(bool aHeat);
	bool GetAHeatEnable();
	void ResetAHeat();
	void SetNewtonianGravity(bool newtonainGravity);
	bool GetNewtonianGrvity();
	void ShowGravityGrid(bool showGrid);
	bool GetGravityGrid();
	void ShowGridCheckerboard(bool enableCheckerboard);
	bool GetGridCheckerboard();
	void ClearSimulation();
	std::vector<Menu*> GetMenuList();
	std::vector<QuickOption*> GetQuickOptions();
	void SetActiveMenu(int menuID);
	int GetActiveMenu();
	void FrameStep(int frames);
	const std::optional<User> &GetUser() const;
	void SetUser(std::optional<User> user);
	Simulation * GetSimulation();
	Renderer * GetRenderer();
	RendererSettings &GetRendererSettings()
	{
		return rendererSettings;
	}
	void SetZoomEnabled(bool enabled);
	bool GetZoomEnabled();
	void SetZoomSize(int size);
	int GetZoomSize();
	void SetZoomFactor(int factor);
	int GetZoomFactor();
	void SetZoomPosition(ui::Point position);
	ui::Point GetZoomPosition();
	bool MouseInZoom(ui::Point position);
	ui::Point AdjustZoomCoords(ui::Point position);
	void SetZoomWindowPosition(ui::Point position);
	ui::Point GetZoomWindowPosition();
	void SetClipboard(std::unique_ptr<GameSave> save);
	void SetPlaceSave(std::unique_ptr<GameSave> save);
	void TransformPlaceSave(Mat2<int> transform, Vec2<int> nudge);

	std::function<void (String)> logSink;
	void Log(String message, bool printToFile);

	std::deque<String> GetLog();
	const GameSave *GetClipboard() const;
	const GameSave *GetPlaceSave() const;
	const GameSave *GetTransformedPlaceSave() const;
	bool GetMouseClickRequired();
	void SetMouseClickRequired(bool mouseClickRequired);
	bool GetIncludePressure();
	void SetIncludePressure(bool includePressure);
	void SetPerfectCircle(bool perfectCircle);
	inline bool GetPerfectCircle() const
	{
		return perfectCircle;
	}

	std::vector<Notification*> GetNotifications();
	void AddNotification(Notification * notification);
	void RemoveNotification(Notification * notification);

	bool AddCustomGol(String ruleString, String nameString, RGB color1, RGB color2);
	bool RemoveCustomGol(const ByteString &identifier);
	void LoadCustomGol();
	void SaveCustomGol();
	std::optional<CustomGOLData> CheckCustomGol(String ruleString, String nameString, RGB color1, RGB color2);

	ByteString SelectNextIdentifier;
	int SelectNextTool;

	void UpdateUpTo(int upTo);
	void BeforeSim();
	void AfterSim();

	// [port] Chunked world API (v100.2.0).
	ChunkWorld &GetWorld() { return world; }
	// [port] Sim view zoom API (v100.2.1; see the viewZoom member).
	// Zoom range matches the v100.1.4 gesture: 1x to 8x.
	static constexpr float ViewZoomMin = 1.0f;
	static constexpr float ViewZoomMax = 8.0f;
	float GetViewZoom() const { return viewZoom; }
	Vec2<float> GetViewPan() const { return viewPan; }
	// Set the zoom, keeping the window cell under anchorFrame (a
	// frame-space point inside the sim rect) under the anchor.
	void SetViewZoom(float newZoom, Vec2<float> anchorFrame);
	// Pan by a finger delta in frame pixels: the view moves with the
	// finger, so the visible region's origin moves the other way,
	// scaled by the zoom.
	void PanViewBy(Vec2<float> fingerDeltaFrame);
	void ResetViewZoom();
	// The one pointer conversion for the sim view: a frame-space
	// point inside the sim rect maps to the window cell displayed
	// there; any other point (UI areas) is returned unchanged, at
	// every zoom level.
	ui::Point ViewToSimPoint(ui::Point framePoint) const;
	// The display direction: the frame-space position at which a
	// window cell is drawn. Exact inverse of ViewToSimPoint.
	Vec2<float> SimToFramePoint(Vec2<float> cell) const;
	// Self-check for the view mapping (the touch layer runs it
	// alongside its display-transform check): UI probe points map
	// identically at 1x and 8x, the sim rect's boundary is exact, and
	// visible-region corner/centre cells round-trip through the
	// display sampling. Restores the live view state before returning.
	bool CheckViewTransform();

	Vec2<int> GetWorldOrigin() const { return worldCam; }
	void SetWorldOrigin(Vec2<int> newOrigin);
	void ShiftWorldOrigin(Vec2<int> delta) { SetWorldOrigin(worldCam + delta); }
	// Re-point `sim` at the focus chunk for the current camera and notify
	// observers if it changed. Also keeps the active box resident.
	void RefreshFocusSim();
	// One full world tick (all resident chunks + seams + residency).
	void TickWorld();
	// Reset to a single empty origin chunk; camera returns to the origin.
	void ResetWorld();
	// [port v100.2.5] World mode toggle (see the standardSim member).
	bool IsInfiniteMode() const { return infiniteMode; }
	void SetInfiniteMode(bool newInfinite);
	std::vector<char> SerialiseWorld();
	bool LoadWorldData(const std::vector<char> &data);

	GameView *GetView() const
	{
		return view;
	}

	int GetQueuedFrames() const
	{
		return queuedFrames;
	}
	void SetQueuedFrames(int newQueuedFrames)
	{
		queuedFrames = newQueuedFrames;
	}
	bool IsSimRunning() const
	{
		return !paused || queuedFrames;
	}

	std::unique_ptr<FrameTime> frameTime;
};
