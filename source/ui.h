#pragma once

#include <SDL.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "audio_engine.h"
#include "util.h"

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace nx {

// SDL2 UI for nxdeck. One 1280x720 layout with two variants:
//  - TV/docked: full mixer (two decks + channel strips + crossfader + library)
//  - handheld: simplified touch-first decks with library / EQ overlays
class App {
 public:
  App();
  ~App();

  bool init();
  void run();
  void shutdown();

 private:
  struct Pointer {
    float x = 0.0f;
    float y = 0.0f;
    bool down = false;
    bool pressed = false;
    bool released = false;
  };

  struct PendingLoad {
    int deckIndex;
    std::string path;
  };

  // --- Platform / input ---
  void pollPlatform();
  void processController();
  void updateMode();
  void moveSelection(int delta);

  // --- Actions ---
  void reloadLibrary();
  void requestLoad(int deckIndex, const std::string& path);
  void startNextLoad();
  void pollLoad();
  static int SDLCALL loadThreadEntry(void* userdata);
  void syncDeck(int deckIndex);
  void setStatus(const std::string& msg);

  // --- Drawing helpers ---
  int drawText(const std::string& text, int x, int y, int scale, SDL_Color color, int align = 0,
               int maxWidthPx = 0);
  void fillRect(const SDL_Rect& r, SDL_Color c);
  void strokeRect(const SDL_Rect& r, SDL_Color c);
  bool hit(const SDL_Rect& r, bool enabled = true) const;
  void drawButton(const SDL_Rect& r, const std::string& label, SDL_Color bg, SDL_Color fg, int scale = 2,
                  bool enabled = true);
  void drawSlider(const SDL_Rect& r, float t, bool vertical, SDL_Color fill, bool enabled = true);
  bool slider(int id, const SDL_Rect& r, float& t, bool vertical, bool enabled = true);
  void fillCircle(int cx, int cy, int radius, SDL_Color c);
  void strokeCircle(int cx, int cy, int radius, SDL_Color c);
  void handlePlatter(int idx, int cx, int cy, int radius);
  void drawPlatter(int idx, int cx, int cy, int radius);

  // --- Screens ---
  enum class BootScreen : std::uint8_t { Splash, Start, Entering, Mixer };
  void updateBootScreen();
  void drawBootScreen();
  void draw();
  void drawTopBar();
  void drawDeckPanel(int idx, const SDL_Rect& r, bool handheld);
  void drawDeckWaveform(int idx, const SDL_Rect& r);
  void drawMixerPanel(const SDL_Rect& r);
  void drawLibraryPanel(const SDL_Rect& r);
  void drawLibraryList(const SDL_Rect& area, int rowH, int gap, int textScale, bool bigButtons);
  void drawHandheldBottom(const SDL_Rect& r);
  void drawLibraryOverlay();
  void drawEqOverlay();

  SDL_Window* window_ = nullptr;
  SDL_Renderer* renderer_ = nullptr;
  bool vsync_ = false;
  std::string rendererName_;

  AudioEngine audio_;
  std::vector<std::string> library_;
  int selected_ = 0;
  int scroll_ = 0;
  std::unordered_map<std::string, std::weak_ptr<const TrackPcm>> cache_;

  bool handheld_ = false;
  bool streamingMode_ = false;  // Future loads use bounded incremental decoding.
  bool showLibrary_ = false;
  int eqDeck_ = -1;  // -1 = closed, 0/1 = EQ overlay for that deck (handheld)
  int activeDeck_ = 0;
  bool quit_ = false;
  bool acceptInput_ = true;
  BootScreen bootScreen_ = BootScreen::Splash;
  Uint64 bootScreenStarted_ = 0;
  bool bootConfirmPressed_ = false;

  Pointer pointer_;
  float mouseX_ = 0.0f, mouseY_ = 0.0f;
  bool mouseDown_ = false;
  int activeSliderId_ = 0;
  bool listDragging_ = false;
  float listDragStartY_ = 0.0f;
  int listDragStartScroll_ = 0;
  int scratchDeck_ = -1;         // platter being dragged with touch/mouse (-1 = none)
  double scratchLastAngle_ = 0.0;
  int padScratchDeck_ = -1;      // deck being scratched with D-pad left/right

  std::vector<PendingLoad> pendingLoads_;
  SDL_mutex* loadMutex_ = nullptr;
  SDL_Thread* loadThread_ = nullptr;
  std::atomic<bool> cancelLoad_{false};
  std::atomic<bool> loadFinished_{false};
  bool loadInProgress_ = false;
  PendingLoad activeLoad_{0, {}};
  LoadResult completedLoad_{};
  std::string loadingBanner_;
  std::unordered_map<std::string, SDL_Texture*> textTexCache_;

  std::string statusMsg_;
  Uint64 statusUntil_ = 0;

  Uint64 lastTicks_ = 0;
  float dt_ = 0.016f;
  int frameCounter_ = 0;

#ifdef __SWITCH__
  PadState pad_{};
  u64 padDown_ = 0;
  u64 padHeld_ = 0;
  HidAnalogStickState stickL_{};
  HidAnalogStickState stickR_{};
#endif
};

}  // namespace nx
