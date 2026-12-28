#include "ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "font8x8.h"

namespace nx {

namespace {

constexpr int kScreenW = 1280;
constexpr int kScreenH = 720;
constexpr int kMaxTextTexCache = 128;
constexpr float kPitchMin = 0.92f;
constexpr float kPitchMax = 1.08f;
constexpr float kEqRangeDb = 12.0f;

// Palette
constexpr SDL_Color kBg{13, 15, 23, 255};
constexpr SDL_Color kPanel{24, 28, 40, 255};
constexpr SDL_Color kPanelHi{36, 43, 61, 255};
constexpr SDL_Color kBorder{52, 61, 86, 255};
constexpr SDL_Color kTrackBg{17, 20, 31, 255};
constexpr SDL_Color kWaveBg{10, 12, 19, 255};
constexpr SDL_Color kListBg{15, 18, 28, 255};
constexpr SDL_Color kRowSel{33, 51, 76, 255};
constexpr SDL_Color kRowSelBar{96, 165, 250, 255};
constexpr SDL_Color kText{232, 236, 244, 255};
constexpr SDL_Color kTextDim{142, 152, 176, 255};
constexpr SDL_Color kTextFaint{88, 98, 122, 255};
constexpr SDL_Color kWhite{255, 255, 255, 255};
constexpr SDL_Color kAccentA{34, 211, 238, 255};
constexpr SDL_Color kAccentB{251, 146, 60, 255};
constexpr SDL_Color kGreen{52, 211, 153, 255};
constexpr SDL_Color kOnGreen{6, 24, 18, 255};
constexpr SDL_Color kYellow{250, 204, 21, 255};
constexpr SDL_Color kOnYellow{35, 26, 4, 255};
constexpr SDL_Color kRed{248, 113, 113, 255};
constexpr SDL_Color kCueBg{110, 58, 20, 255};
constexpr SDL_Color kCueFg{253, 230, 138, 255};
constexpr SDL_Color kPlayBg{24, 64, 52, 255};
constexpr SDL_Color kIndigoBg{48, 46, 120, 255};
constexpr SDL_Color kIndigoFg{199, 210, 254, 255};

enum SliderId {
  SID_PITCH_A = 10,
  SID_PITCH_B = 11,
  SID_XFADE = 12,
  SID_MIX = 100,   // + deck * 10 + band (0 low, 1 mid, 2 high, 3 volume)
  SID_HH_VOLA = 200,
  SID_HH_VOLB = 201,
  SID_HH_PITCH_A = 202,
  SID_HH_PITCH_B = 203,
  SID_HH_XFADE = 204,
  SID_EQ_OVERLAY = 300,  // + band
};

SDL_Color withAlpha(SDL_Color c, Uint8 a) {
  c.a = a;
  return c;
}

bool pointIn(const SDL_Rect& r, float x, float y) {
  return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

SDL_Rect expandRect(const SDL_Rect& r, int by) {
  return {r.x - by, r.y - by, r.w + 2 * by, r.h + 2 * by};
}

std::string fitText(const std::string& s, int maxChars) {
  if (maxChars <= 0) return std::string();
  if (static_cast<int>(s.size()) <= maxChars) return s;
  if (maxChars <= 2) return s.substr(0, static_cast<size_t>(maxChars));
  return s.substr(0, static_cast<size_t>(maxChars - 2)) + "..";
}

float deckPitchT(double rate) {
  return clampf(static_cast<float>((rate - kPitchMin) / (kPitchMax - kPitchMin)), 0.0f, 1.0f);
}

std::string trackDisplayName(const std::string& path) {
  std::string s = sanitizeForDisplay(fileStem(path));
  if (s.empty()) s = "UNTITLED";
  return s;
}

}  // namespace

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

App::App() = default;
App::~App() { shutdown(); }

bool App::init() {
  logInit();
  ensureBaseDirs();
  logDirDiagnostics();
  logMsg("nxdeck starting (base=%s)", baseDir().c_str());

  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS) != 0) {
    logMsg("SDL_Init failed: %s", SDL_GetError());
    return false;
  }

  loadMutex_ = SDL_CreateMutex();
  if (!loadMutex_) {
    logMsg("SDL_CreateMutex failed: %s", SDL_GetError());
    return false;
  }

#ifdef __SWITCH__
  const Uint32 windowFlags = SDL_WINDOW_FULLSCREEN;
#else
  const Uint32 windowFlags = SDL_WINDOW_SHOWN;
  const char* uiEnv = std::getenv("NXDECK_UI");
  handheld_ = (uiEnv && std::strcmp(uiEnv, "handheld") == 0);
#endif

  window_ = SDL_CreateWindow("nxdeck", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, kScreenW, kScreenH,
                             windowFlags);
  if (!window_) {
    logMsg("SDL_CreateWindow failed: %s", SDL_GetError());
    return false;
  }

  Uint32 rendererFlags = SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC;
  renderer_ = SDL_CreateRenderer(window_, -1, rendererFlags);
  if (!renderer_) {
    rendererFlags = SDL_RENDERER_SOFTWARE;
    renderer_ = SDL_CreateRenderer(window_, -1, rendererFlags);
  }
  if (!renderer_) {
    logMsg("SDL_CreateRenderer failed: %s", SDL_GetError());
    return false;
  }
  vsync_ = (rendererFlags & SDL_RENDERER_PRESENTVSYNC) != 0;
  SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

  SDL_RendererInfo rinfo;
  SDL_zero(rinfo);
  if (SDL_GetRendererInfo(renderer_, &rinfo) == 0 && rinfo.name) rendererName_ = rinfo.name;
  logMsg("renderer: %s (vsync=%d)", rendererName_.c_str(), vsync_ ? 1 : 0);

  if (!audio_.init()) {
    logMsg("audio initialization failed: %s", audio_.status().c_str());
    return false;
  }

#ifdef __SWITCH__
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  padInitializeDefault(&pad_);
  hidInitializeTouchScreen();
  handheld_ = appletGetOperationMode() == AppletOperationMode_Handheld;
  logMsg("UI mode: %s", handheld_ ? "handheld" : "TV");
#endif

  reloadLibrary();
  logMsg("%s", audio_.status().c_str());
  lastTicks_ = SDL_GetTicks64();
  bootScreen_ = BootScreen::Splash;
  bootScreenStarted_ = lastTicks_;
  return true;
}

void App::shutdown() {
  if (loadThread_) {
    cancelLoad_.store(true, std::memory_order_release);
    SDL_WaitThread(loadThread_, nullptr);
    loadThread_ = nullptr;
  }
  loadInProgress_ = false;
  loadingBanner_.clear();
  cancelLoad_.store(false, std::memory_order_release);
  loadFinished_.store(false, std::memory_order_release);
  if (loadMutex_) {
    SDL_DestroyMutex(loadMutex_);
    loadMutex_ = nullptr;
  }
  audio_.shutdown();
  if (renderer_) {
    SDL_DestroyRenderer(renderer_);
    renderer_ = nullptr;
  }
  if (window_) {
    SDL_DestroyWindow(window_);
    window_ = nullptr;
  }
  if (SDL_WasInit(0) != 0) SDL_Quit();
  logShutdown();
}

void App::run() {
  while (!quit_) {
    const Uint64 frameStart = SDL_GetTicks64();
    dt_ = lastTicks_ ? clampf(static_cast<float>(frameStart - lastTicks_) / 1000.0f, 0.001f, 0.1f) : 0.016f;
    lastTicks_ = frameStart;

    pollPlatform();
    updateBootScreen();
    if (quit_) break;
    // NOTE: no appletMainLoop() here. SDL2's Switch video driver already calls it
    // inside SWITCH_PumpEvents (during SDL_PollEvent) and pushes SDL_QUIT when the
    // applet requests exit; calling it again would consume applet messages twice.
    if (++frameCounter_ % 15 == 0) updateMode();

    processController();
    pollLoad();
    audio_.reapStreamSessions();  // Reclaim retired decoder sessions off the audio thread.
    startNextLoad();
    draw();
    SDL_RenderPresent(renderer_);

    if (!vsync_) {
      const Uint64 elapsed = SDL_GetTicks64() - frameStart;
      if (elapsed < 16) SDL_Delay(static_cast<Uint32>(16 - elapsed));
    }
  }
  logMsg("main loop ended");
}

// ---------------------------------------------------------------------------
// Input / platform
// ---------------------------------------------------------------------------

void App::pollPlatform() {
  SDL_Event ev;
  while (SDL_PollEvent(&ev)) {
    switch (ev.type) {
      case SDL_QUIT:
        quit_ = true;
        break;
      case SDL_MOUSEMOTION:
        mouseX_ = static_cast<float>(ev.motion.x);
        mouseY_ = static_cast<float>(ev.motion.y);
        break;
      case SDL_MOUSEBUTTONDOWN:
        if (ev.button.button == SDL_BUTTON_LEFT) {
          mouseDown_ = true;
          mouseX_ = static_cast<float>(ev.button.x);
          mouseY_ = static_cast<float>(ev.button.y);
        }
        break;
      case SDL_MOUSEBUTTONUP:
        if (ev.button.button == SDL_BUTTON_LEFT) {
          mouseDown_ = false;
          mouseX_ = static_cast<float>(ev.button.x);
          mouseY_ = static_cast<float>(ev.button.y);
        }
        break;
      case SDL_KEYDOWN:
        if (!ev.key.repeat) {
          if (bootScreen_ == BootScreen::Start &&
              (ev.key.keysym.sym == SDLK_RETURN || ev.key.keysym.sym == SDLK_SPACE)) {
            bootConfirmPressed_ = true;
          }
          if (ev.key.keysym.sym == SDLK_ESCAPE) quit_ = true;
#ifndef __SWITCH__
          if (ev.key.keysym.sym == SDLK_F1) {
            handheld_ = !handheld_;
            showLibrary_ = false;
            eqDeck_ = -1;
          }
#endif
        }
        break;
      default:
        break;
    }
  }

  const bool prevDown = pointer_.down;
#ifdef __SWITCH__
  padUpdate(&pad_);
  padDown_ = padGetButtonsDown(&pad_);
  padHeld_ = padGetButtons(&pad_);
  stickL_ = padGetStickPos(&pad_, 0);
  stickR_ = padGetStickPos(&pad_, 1);

  HidTouchScreenState touch;
  std::memset(&touch, 0, sizeof(touch));
  hidGetTouchScreenStates(&touch, 1);
  if (touch.count > 0) {
    pointer_.x = static_cast<float>(touch.touches[0].x);
    pointer_.y = static_cast<float>(touch.touches[0].y);
    pointer_.down = true;
  } else {
    pointer_.down = false;
  }
#else
  pointer_.x = mouseX_;
  pointer_.y = mouseY_;
  pointer_.down = mouseDown_;
#endif
  pointer_.x = clampf(pointer_.x, 0.0f, static_cast<float>(kScreenW - 1));
  pointer_.y = clampf(pointer_.y, 0.0f, static_cast<float>(kScreenH - 1));
  pointer_.pressed = pointer_.down && !prevDown;
  pointer_.released = !pointer_.down && prevDown;
}

void App::updateMode() {
#ifndef __SWITCH__
  return;
#else
  const bool hh = appletGetOperationMode() == AppletOperationMode_Handheld;
  if (hh != handheld_) {
    handheld_ = hh;
    showLibrary_ = false;
    eqDeck_ = -1;
    activeSliderId_ = 0;
    listDragging_ = false;
    logMsg("UI mode changed: %s", handheld_ ? "handheld" : "TV");
  }
#endif
}

void App::moveSelection(int delta) {
  if (library_.empty()) return;
  const int n = static_cast<int>(library_.size());
  selected_ = std::max(0, std::min(n - 1, selected_ + delta));
}

void App::processController() {
  if (bootScreen_ != BootScreen::Mixer) return;
#ifdef __SWITCH__
  const float dead = 0.22f;
  auto applyDeadzone = [dead](float v) {
    const float a = std::fabs(v);
    if (a < dead) return 0.0f;
    return (v > 0.0f ? 1.0f : -1.0f) * (a - dead) / (1.0f - dead);
  };
  const float lx = applyDeadzone(stickL_.x / 32767.0f);
  const float rx = applyDeadzone(stickR_.x / 32767.0f);
  const float ry = applyDeadzone(stickR_.y / 32767.0f);

  // Continuous controls: velocity style, so they stay where you leave them.
  if (lx != 0.0f) audio_.setCrossfader(audio_.crossfader() + lx * dt_ * 1.3f);
  if (rx != 0.0f || ry != 0.0f) {
    Deck& act = audio_.deck(activeDeck_);
    if (rx != 0.0f) act.setRate(clampd(act.rate() + rx * dt_ * 0.25, 0.5, 2.0));
    if (ry != 0.0f) act.setVolume(clampf(act.volume() + ry * dt_ * 0.9f, 0.0f, 1.0f));
  }

  const u64 k = padDown_;
  if (k & HidNpadButton_Plus) {
    if (padScratchDeck_ >= 0) {
      audio_.deck(padScratchDeck_).endScratch();
      padScratchDeck_ = -1;
    }
    quit_ = true;
    return;
  }

  // Hold D-pad Left/Right to scratch (audibly rewind/forward) the active deck.
  // Releasing lets go: playback resumes if it was playing, otherwise stops.
  {
    const bool overlayOpen = showLibrary_ || eqDeck_ >= 0;
    const bool scratchHeld =
        !overlayOpen && (padHeld_ & (HidNpadButton_Left | HidNpadButton_Right)) != 0;
    if (padScratchDeck_ >= 0 && (!scratchHeld || padScratchDeck_ != activeDeck_)) {
      audio_.deck(padScratchDeck_).endScratch();
      padScratchDeck_ = -1;
    }
    if (scratchHeld && !audio_.streamSelected(activeDeck_)) {
      Deck& sd = audio_.deck(activeDeck_);
      if (sd.track()) {
        if (padScratchDeck_ != activeDeck_) {
          sd.beginScratch();
          padScratchDeck_ = activeDeck_;
        }
        double sign = 0.0;
        if (padHeld_ & HidNpadButton_Left) sign -= 1.0;
        if (padHeld_ & HidNpadButton_Right) sign += 1.0;
        sd.scratchMoveSeconds(sign * 0.9 * static_cast<double>(dt_));
      }
    }
  }

  if (k == 0) return;

  if ((k & HidNpadButton_StickL) && (k & HidNpadButton_StickR)) {
    streamingMode_ = !streamingMode_;
    showLibrary_ = false;
    eqDeck_ = -1;
    setStatus(streamingMode_ ? "STREAM MODE: BOUNDED PCM" : "LOCAL MODE: FULL TRACK");
    return;
  }

  if (showLibrary_ || eqDeck_ >= 0) {
    if (k & HidNpadButton_B) {
      showLibrary_ = false;
      eqDeck_ = -1;
      return;
    }
    if (showLibrary_) {
      if (k & HidNpadButton_Up) moveSelection(-1);
      if (k & HidNpadButton_Down) moveSelection(1);
      if (!library_.empty()) {
        if (k & HidNpadButton_A) {
          requestLoad(0, library_[selected_]);
          if (handheld_) showLibrary_ = false;
        }
        if (k & HidNpadButton_X) {
          requestLoad(1, library_[selected_]);
          if (handheld_) showLibrary_ = false;
        }
      }
    }
    return;
  }

  Deck& a = audio_.deck(0);
  Deck& b = audio_.deck(1);
  Deck& act = audio_.deck(activeDeck_);
  const int other = 1 - activeDeck_;

  if (!library_.empty()) {
    if (k & HidNpadButton_A) requestLoad(0, library_[selected_]);
    if (k & HidNpadButton_X) requestLoad(1, library_[selected_]);
  }
  if (k & HidNpadButton_Up) moveSelection(-1);
  if (k & HidNpadButton_Down) moveSelection(1);
  auto togglePlayback = [this](int deckIndex) {
    if (audio_.streamSelected(deckIndex)) {
      if (audio_.streamPlaying(deckIndex)) {
        audio_.pauseStream(deckIndex);
      } else if (!audio_.playStream(deckIndex)) {
        setStatus(audio_.streamFailed(deckIndex) ? "STREAM DECODE FAILED" :
                  (audio_.streamEnded(deckIndex) ? "STREAM ENDED - RELOAD TRACK" : "STREAM BUFFERING"));
      }
    } else {
      audio_.deck(deckIndex).togglePlay();
    }
  };

  if (k & HidNpadButton_L) togglePlayback(0);
  if (k & HidNpadButton_R) togglePlayback(1);
  if (k & HidNpadButton_ZL) {
    if (audio_.streamSelected(0)) setStatus("CUE/SEEK NOT YET AVAILABLE IN STREAM MODE");
    else a.cue();
  }
  if (k & HidNpadButton_ZR) {
    if (audio_.streamSelected(1)) setStatus("CUE/SEEK NOT YET AVAILABLE IN STREAM MODE");
    else b.cue();
  }
  if (k & HidNpadButton_Y) syncDeck(activeDeck_);
  if (k & HidNpadButton_B) {
    if (audio_.streamSelected(activeDeck_)) setStatus("LOOP NOT YET AVAILABLE IN STREAM MODE");
    else act.toggleLoop4();
  }
  if (k & HidNpadButton_Minus) activeDeck_ = other;
  if (handheld_ && (k & HidNpadButton_StickR)) {
    showLibrary_ = !showLibrary_;
    eqDeck_ = -1;
  }
  if (handheld_ && (k & HidNpadButton_StickL)) {
    eqDeck_ = (eqDeck_ == activeDeck_) ? -1 : activeDeck_;
    showLibrary_ = false;
  }
#endif
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

void App::setStatus(const std::string& msg) {
  statusMsg_ = sanitizeForDisplay(msg);
  if (statusMsg_.size() > 72) statusMsg_ = statusMsg_.substr(0, 70) + "..";
  statusUntil_ = SDL_GetTicks64() + 4500;
  logMsg("status: %s", statusMsg_.c_str());
}

void App::reloadLibrary() {
  library_ = scanAudioFiles(musicDir());
  if (library_.empty()) {
    selected_ = 0;
  } else {
    selected_ = std::max(0, std::min(selected_, static_cast<int>(library_.size()) - 1));
  }
  scroll_ = 0;
  logMsg("library: %d tracks in %s", static_cast<int>(library_.size()), musicDir().c_str());
}

void App::requestLoad(int deckIndex, const std::string& path) {
  if (path.empty() || deckIndex < 0 || deckIndex > 1) return;
  const char deckName = deckIndex == 0 ? 'A' : 'B';

  // Latest request for a deck replaces anything still queued for that deck.
  pendingLoads_.erase(std::remove_if(pendingLoads_.begin(), pendingLoads_.end(),
                                     [deckIndex](const PendingLoad& p) { return p.deckIndex == deckIndex; }),
                      pendingLoads_.end());

  // Same track already decoding for this deck: nothing to do.
  if (loadInProgress_ && activeLoad_.deckIndex == deckIndex && activeLoad_.path == path &&
      !cancelLoad_.load(std::memory_order_acquire)) {
    logMsg("loader: '%s' already loading for deck %c", path.c_str(), deckName);
    return;
  }

  pendingLoads_.push_back({deckIndex, path});

  // A newer choice for the same deck supersedes the decode in progress.
  if (loadInProgress_ && activeLoad_.deckIndex == deckIndex &&
      !cancelLoad_.load(std::memory_order_acquire)) {
    cancelLoad_.store(true, std::memory_order_release);
    logMsg("loader: cancelling '%s' (deck %c superseded)", activeLoad_.path.c_str(), deckName);
  }
}

int SDLCALL App::loadThreadEntry(void* userdata) {
  auto* app = static_cast<App*>(userdata);
  if (!app) return -1;

  // Lower priority keeps decoding/analysis from contending with audio mixing.
  if (SDL_SetThreadPriority(SDL_THREAD_PRIORITY_LOW) != 0) {
    logMsg("loader: could not lower thread priority: %s", SDL_GetError());
  }
  const std::string path = app->activeLoad_.path;
  const int deckIndex = app->activeLoad_.deckIndex;
  logMsg("loading %s (deck %c)", path.c_str(), deckIndex == 0 ? 'A' : 'B');

  LoadResult result = loadTrackPcm(path, &app->cancelLoad_);

  SDL_LockMutex(app->loadMutex_);
  app->completedLoad_ = std::move(result);
  SDL_UnlockMutex(app->loadMutex_);
  app->loadFinished_.store(true, std::memory_order_release);
  return 0;
}

void App::startNextLoad() {
  if (loadInProgress_ || pendingLoads_.empty()) return;

  PendingLoad request = std::move(pendingLoads_.front());
  pendingLoads_.erase(pendingLoads_.begin());

  if (!streamingMode_ && audio_.streamSelected(request.deckIndex)) {
    if (!audio_.unloadStream(request.deckIndex)) {
      setStatus("STREAM SWITCH BUSY: TRY AGAIN");
      return;
    }
  }

  if (streamingMode_) {
    pointer_.pressed = false;
    listDragging_ = false;
    activeSliderId_ = 0;
    loadingBanner_ = sanitizeForDisplay(trackDisplayName(request.path));
    const bool loaded = audio_.loadStream(request.deckIndex, request.path);
    loadingBanner_.clear();
    if (loaded) {
      setStatus(std::string("STREAM ") + (request.deckIndex == 0 ? "A" : "B") + ": BUFFERING");
      if (handheld_ && pendingLoads_.empty()) showLibrary_ = false;
    } else {
      setStatus(std::string("STREAM LOAD FAILED: ") + trackDisplayName(request.path));
    }
    return;
  }

  std::shared_ptr<const TrackPcm> track;
  auto cached = cache_.find(request.path);
  if (cached != cache_.end()) track = cached->second.lock();
  if (track) {
    audio_.deck(request.deckIndex).load(track);
    setStatus(std::string(request.deckIndex == 0 ? "DECK A <- " : "DECK B <- ") + track->title);
    if (handheld_) showLibrary_ = false;
    return;
  }

  if (!loadMutex_) {
    setStatus("LOAD FAILED: loader unavailable");
    return;
  }

  activeLoad_ = std::move(request);
  loadingBanner_ = sanitizeForDisplay(trackDisplayName(activeLoad_.path));
  pointer_.pressed = false;
  listDragging_ = false;
  activeSliderId_ = 0;
  cancelLoad_.store(false, std::memory_order_release);
  loadFinished_.store(false, std::memory_order_release);
  SDL_LockMutex(loadMutex_);
  completedLoad_ = LoadResult{};
  SDL_UnlockMutex(loadMutex_);
  loadInProgress_ = true;
  loadThread_ = SDL_CreateThread(&App::loadThreadEntry, "nxdeck-track-loader", this);
  if (!loadThread_) {
    loadInProgress_ = false;
    loadingBanner_.clear();
    setStatus(std::string("LOAD FAILED: ") + SDL_GetError());
  }
}

void App::pollLoad() {
  if (!loadInProgress_ || !loadFinished_.load(std::memory_order_acquire)) return;

  if (loadThread_) {
    SDL_WaitThread(loadThread_, nullptr);
    loadThread_ = nullptr;
  }

  LoadResult result;
  SDL_LockMutex(loadMutex_);
  result = std::move(completedLoad_);
  completedLoad_ = LoadResult{};
  SDL_UnlockMutex(loadMutex_);

  const bool superseded = cancelLoad_.load(std::memory_order_acquire);
  loadInProgress_ = false;
  loadFinished_.store(false, std::memory_order_release);
  cancelLoad_.store(false, std::memory_order_release);
  loadingBanner_.clear();

  if (superseded || (!result.track && result.error == "cancelled")) {
    logMsg("load cancelled: %s", activeLoad_.path.c_str());
    return;
  }
  if (!result.track) {
    setStatus("LOAD FAILED: " + result.error);
    logMsg("load failed: %s (%s)", activeLoad_.path.c_str(), result.error.c_str());
    return;
  }

  std::shared_ptr<const TrackPcm> track = std::move(result.track);
  cache_[activeLoad_.path] = track;
  audio_.deck(activeLoad_.deckIndex).load(track);
  setStatus(std::string(activeLoad_.deckIndex == 0 ? "DECK A <- " : "DECK B <- ") + track->title);
  if (handheld_ && pendingLoads_.empty()) showLibrary_ = false;
}

void App::syncDeck(int deckIndex) {
  if (audio_.streamSelected(deckIndex) || audio_.streamSelected(1 - deckIndex)) {
    setStatus("BPM SYNC NOT YET AVAILABLE IN STREAM MODE");
    return;
  }
  Deck& d = audio_.deck(deckIndex);
  Deck& o = audio_.deck(1 - deckIndex);
  const double mine = d.baseBpm();
  const double target = o.effectiveBpm();
  if (mine > 0.0 && target > 0.0) {
    d.syncToBpm(target);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "SYNC: DECK %c -> %.1f BPM", deckIndex == 0 ? 'A' : 'B', d.effectiveBpm());
    setStatus(buf);
  } else {
    setStatus("SYNC: BPM unavailable on one deck");
  }
}

// ---------------------------------------------------------------------------
// Drawing helpers
// ---------------------------------------------------------------------------

void App::fillRect(const SDL_Rect& r, SDL_Color c) {
  SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
  SDL_RenderFillRect(renderer_, &r);
}

void App::strokeRect(const SDL_Rect& r, SDL_Color c) {
  SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
  SDL_RenderDrawRect(renderer_, &r);
}

int App::drawText(const std::string& text, int x, int y, int scale, SDL_Color color, int align, int maxWidthPx) {
  // Text is rendered through cached textures built from the 8x8 bitmap font
  // (scale-adjusted). This is smoother/cheaper on the Switch GLES2 backend than
  // issuing one SDL_RenderFillRect per glyph pixel, and avoids texture atlases.
  if (scale <= 0) return 0;
  std::string s = text;
  if (maxWidthPx > 0) {
    const int maxChars = maxWidthPx / (8 * scale);
    s = fitText(s, maxChars);
  }
  const int width = static_cast<int>(s.size()) * 8 * scale;
  int dx = x;
  if (align == 1) dx = x - width / 2;
  else if (align == 2) dx = x - width;
  if (width <= 0 || scale <= 0) return width;

  std::string key;
  key.reserve(s.size() + 48);
  key += s;
  key += '\x1f';
  key += std::to_string(scale);
  key += '\x1f';
  char cbuf[32];
  std::snprintf(cbuf, sizeof(cbuf), "%d,%d,%d,%d", color.r, color.g, color.b, color.a);
  key += cbuf;

  auto it = textTexCache_.find(key);
  if (it == textTexCache_.end()) {
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(32, width, 8 * scale, 32, SDL_PIXELFORMAT_RGBA8888);
    if (!surface) return width;
    for (size_t i = 0; i < s.size(); ++i) {
      unsigned char c = static_cast<unsigned char>(s[i]);
      if (c < 32 || c >= 127) c = '?';
      for (int row = 0; row < 8; ++row) {
        const unsigned bits = kFont8x8[c][row];
        for (int col = 0; col < 8; ++col) {
          if (((bits >> col) & 1u) != 0) {
            SDL_Rect r{static_cast<int>(i * 8 * scale + col * scale),
                        row * scale, scale, scale};
            const Uint32 uc =
                ((Uint32)color.r << 24) | ((Uint32)color.g << 16) | ((Uint32)color.b << 8) | (Uint32)color.a;
            SDL_FillRect(surface, &r, uc);
          }
        }
      }
    }
    SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer_, surface);
    SDL_FreeSurface(surface);
    if (!tex) return width;
    if (textTexCache_.size() >= kMaxTextTexCache) textTexCache_.clear();
    textTexCache_.emplace(key, tex);
    it = textTexCache_.find(key);
  }

  SDL_Texture* tex = it->second;
  SDL_Rect dst{dx, y, width, 8 * scale};
  SDL_RenderCopy(renderer_, tex, nullptr, &dst);
  return width;
}

bool App::hit(const SDL_Rect& r, bool enabled) const {
  return enabled && acceptInput_ && pointer_.pressed && pointIn(r, pointer_.x, pointer_.y);
}

void App::drawButton(const SDL_Rect& r, const std::string& label, SDL_Color bg, SDL_Color fg, int scale,
                     bool enabled) {
  if (!enabled) {
    bg = kPanelHi;
    fg = kTextFaint;
  }
  fillRect(r, bg);
  strokeRect(r, enabled ? withAlpha(fg, 70) : kBorder);
  drawText(label, r.x + r.w / 2, r.y + (r.h - 8 * scale) / 2, scale, fg, 1, r.w - 6);
}

void App::drawSlider(const SDL_Rect& r, float t, bool vertical, SDL_Color fill, bool enabled) {
  fillRect(r, kTrackBg);
  strokeRect(r, kBorder);
  t = clampf(t, 0.0f, 1.0f);
  if (!enabled) {
    const SDL_Color thumb = kTextFaint;
    if (vertical) {
      const int ty = r.y + r.h - static_cast<int>(r.h * t);
      fillRect({r.x - 3, ty - 2, r.w + 6, 4}, thumb);
    } else {
      const int tx = r.x + static_cast<int>(r.w * t);
      fillRect({tx - 2, r.y - 3, 4, r.h + 6}, thumb);
    }
    return;
  }
  if (vertical) {
    const int h = static_cast<int>(r.h * t);
    if (h > 0) fillRect({r.x, r.y + r.h - h, r.w, h}, fill);
    const int ty = r.y + r.h - h;
    fillRect({r.x - 3, ty - 2, r.w + 6, 4}, kText);
  } else {
    const int w = static_cast<int>(r.w * t);
    if (w > 0) fillRect({r.x, r.y, w, r.h}, fill);
    const int tx = r.x + w;
    fillRect({tx - 2, r.y - 3, 4, r.h + 6}, kText);
  }
}

bool App::slider(int id, const SDL_Rect& r, float& t, bool vertical, bool enabled) {
  if (!enabled) return false;
  if (acceptInput_ && pointer_.pressed && pointIn(expandRect(r, 10), pointer_.x, pointer_.y)) activeSliderId_ = id;
  bool changed = false;
  if (activeSliderId_ == id) {
    if (acceptInput_ && pointer_.down) {
      float nt = vertical ? 1.0f - (pointer_.y - r.y) / static_cast<float>(r.h)
                          : (pointer_.x - r.x) / static_cast<float>(r.w);
      nt = clampf(nt, 0.0f, 1.0f);
      if (nt != t) {
        t = nt;
        changed = true;
      }
    }
    if (!pointer_.down || !acceptInput_) activeSliderId_ = 0;
  }
  return changed;
}

void App::fillCircle(int cx, int cy, int radius, SDL_Color c) {
  if (radius <= 0) return;
  SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
  for (int dy = -radius; dy <= radius; dy += 2) {
    const float t = static_cast<float>(dy) / static_cast<float>(radius);
    const int half = static_cast<int>(std::sqrt(std::max(0.0f, 1.0f - t * t)) * radius);
    SDL_Rect row{cx - half, cy + dy, half * 2 + 1, 2};
    SDL_RenderFillRect(renderer_, &row);
  }
}

void App::strokeCircle(int cx, int cy, int radius, SDL_Color c) {
  if (radius <= 0) return;
  SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
  constexpr int kSegs = 72;
  int px = cx + radius;
  int py = cy;
  for (int i = 1; i <= kSegs; ++i) {
    const float a = static_cast<float>(i) * 2.0f * kPi / static_cast<float>(kSegs);
    const int nx = cx + static_cast<int>(std::lround(std::cos(a) * radius));
    const int ny = cy + static_cast<int>(std::lround(std::sin(a) * radius));
    SDL_RenderDrawLine(renderer_, px, py, nx, ny);
    px = nx;
    py = ny;
  }
}

void App::handlePlatter(int idx, int cx, int cy, int radius) {
  Deck& d = audio_.deck(idx);
  if (audio_.streamSelected(idx)) {
    if (scratchDeck_ == idx) scratchDeck_ = -1;
    return;
  }
  const bool has = static_cast<bool>(d.track());

  if (scratchDeck_ == idx && (!pointer_.down || !acceptInput_)) {
    d.endScratch();
    scratchDeck_ = -1;
    return;
  }
  if (!pointer_.down || !acceptInput_) return;

  const float dx = pointer_.x - static_cast<float>(cx);
  const float dy = pointer_.y - static_cast<float>(cy);
  const float dist = std::sqrt(dx * dx + dy * dy);
  const double angle = static_cast<double>(std::atan2(dy, dx));

  if (scratchDeck_ == idx) {
    if (!has) {
      d.endScratch();
      scratchDeck_ = -1;
      return;
    }
    double delta = angle - scratchLastAngle_;
    while (delta > kPi) delta -= 2.0 * kPi;
    while (delta < -kPi) delta += 2.0 * kPi;
    scratchLastAngle_ = angle;
    // One full turn of the virtual platter = 1.8 s of audio (33 1/3 RPM feel).
    d.scratchMoveSeconds(delta / (2.0 * kPi) * 1.8);
    return;
  }

  if (pointer_.pressed && has && dist <= static_cast<float>(radius + 8) && scratchDeck_ < 0) {
    scratchDeck_ = idx;
    scratchLastAngle_ = angle;
    activeDeck_ = idx;
    d.beginScratch();
    pointer_.pressed = false;
  }
}

void App::drawPlatter(int idx, int cx, int cy, int radius) {
  Deck& d = audio_.deck(idx);
  auto track = d.track();
  const bool streaming = audio_.streamSelected(idx);
  const bool has = streaming || static_cast<bool>(track);
  const bool scratching = !streaming && d.isScratching();
  const SDL_Color acc = idx == 0 ? kAccentA : kAccentB;

  const SDL_Color rim = scratching ? kYellow : (activeDeck_ == idx ? withAlpha(acc, 230) : kBorder);
  fillCircle(cx, cy, radius + 2, rim);
  fillCircle(cx, cy, radius - 1, has ? SDL_Color{17, 19, 28, 255} : SDL_Color{14, 16, 24, 255});

  if (!has) {
    drawText("NO DISC", cx, cy - (radius >= 60 ? 8 : 4), radius >= 60 ? 2 : 1, kTextFaint, 1);
    return;
  }

  strokeCircle(cx, cy, static_cast<int>(radius * 0.86f), withAlpha(kBorder, 170));
  strokeCircle(cx, cy, static_cast<int>(radius * 0.68f), withAlpha(kBorder, 120));
  strokeCircle(cx, cy, static_cast<int>(radius * 0.50f), withAlpha(kBorder, 120));

  const int labelR = std::max(8, static_cast<int>(radius * 0.28f));
  fillCircle(cx, cy, labelR, idx == 0 ? SDL_Color{16, 78, 96, 255} : SDL_Color{104, 54, 24, 255});
  strokeCircle(cx, cy, labelR, withAlpha(acc, 220));
  drawText(streaming ? "S" : (idx == 0 ? "A" : "B"),
           cx, cy - (radius >= 60 ? 8 : 4), radius >= 60 ? 2 : 1, acc, 1);

  // Marker spoke rotates with the playhead for local and streamed tracks.
  const double position = streaming ? audio_.streamPositionSeconds(idx) : d.positionSeconds();
  const double rev = position / 1.8;
  const double frac = rev - std::floor(rev);
  const double ang = frac * 2.0 * kPi - kPi * 0.5;
  const double ca = std::cos(ang);
  const double sa = std::sin(ang);
  const double r0 = static_cast<double>(labelR + 2);
  const double r1 = static_cast<double>(radius - 4);
  SDL_SetRenderDrawColor(renderer_, kWhite.r, kWhite.g, kWhite.b, 255);
  SDL_RenderDrawLine(renderer_, cx + static_cast<int>(std::lround(ca * r0)),
                     cy + static_cast<int>(std::lround(sa * r0)),
                     cx + static_cast<int>(std::lround(ca * r1)),
                     cy + static_cast<int>(std::lround(sa * r1)));
  fillCircle(cx + static_cast<int>(std::lround(ca * (r1 - 2))),
             cy + static_cast<int>(std::lround(sa * (r1 - 2))), radius >= 60 ? 4 : 3, kYellow);
}

// ---------------------------------------------------------------------------
// Boot presentation
// ---------------------------------------------------------------------------

void App::updateBootScreen() {
  const Uint64 now = SDL_GetTicks64();
  const Uint64 elapsed = now - bootScreenStarted_;
  if (bootScreen_ == BootScreen::Splash && elapsed >= 2600) {
    bootScreen_ = BootScreen::Start;
    bootScreenStarted_ = now;
    bootConfirmPressed_ = false;
    pointer_.pressed = false;
    return;
  }
  if (bootScreen_ == BootScreen::Start) {
    bool confirm = bootConfirmPressed_ || pointer_.pressed;
#ifdef __SWITCH__
    confirm = confirm || (padDown_ & HidNpadButton_A) != 0;
#endif
    if (confirm) {
      bootScreen_ = BootScreen::Entering;
      bootScreenStarted_ = now;
      bootConfirmPressed_ = false;
      pointer_.pressed = false;
    }
    return;
  }
  if (bootScreen_ == BootScreen::Entering && elapsed >= 520) {
    bootScreen_ = BootScreen::Mixer;
    bootScreenStarted_ = now;
    setStatus("WELCOME TO NXDECK");
  }
}

void App::drawBootScreen() {
  const Uint64 now = SDL_GetTicks64();
  const float elapsed = static_cast<float>(now - bootScreenStarted_) / 1000.0f;
  const auto fade = [](float t, float duration) {
    return static_cast<Uint8>(std::lround(255.0f * clampf(t / duration, 0.0f, 1.0f)));
  };
  Uint8 alpha = 255;
  if (bootScreen_ == BootScreen::Splash) {
    if (elapsed < 0.60f) alpha = fade(elapsed, 0.60f);
    else if (elapsed > 2.00f) alpha = fade(2.60f - elapsed, 0.60f);
  } else if (bootScreen_ == BootScreen::Start) {
    alpha = fade(elapsed, 0.65f);
  } else if (bootScreen_ == BootScreen::Entering) {
    alpha = fade(0.52f - elapsed, 0.52f);
  }

  SDL_SetRenderDrawColor(renderer_, 7, 10, 18, 255);
  SDL_RenderClear(renderer_);

  SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
  const SDL_Color cyan{34, 211, 238, alpha};
  const SDL_Color amber{251, 146, 60, alpha};
  const SDL_Color white{235, 242, 250, alpha};
  const SDL_Color muted{119, 139, 164, alpha};

  if (bootScreen_ == BootScreen::Splash) {
    // The splash is a standalone brand ident: a vinyl platter and tonearm.
    // It deliberately does not reuse the start screen's waveform or frame.
    const int discX = 640;
    const int discY = 270;
    fillCircle(discX, discY, 158, SDL_Color{18, 25, 39, alpha});
    fillCircle(discX, discY, 148, SDL_Color{7, 11, 20, alpha});

    // Fine concentric grooves, rendered as segmented circles.
    for (int ring = 0; ring < 9; ++ring) {
      const float radius =  70.0f + static_cast<float>(ring) * 8.0f;
      const Uint8 a = static_cast<Uint8>(alpha * (0.20f + ring * 0.025f));
      SDL_SetRenderDrawColor(renderer_, 115, 137, 161, a);
      for (int seg = 0; seg < 96; ++seg) {
        const float a0 = static_cast<float>(seg) * 6.2831853f / 96.0f;
        const float a1 = static_cast<float>(seg + 1) * 6.2831853f / 96.0f;
        SDL_RenderDrawLine(renderer_,
            discX + static_cast<int>(std::lround(std::cos(a0) * radius)),
            discY + static_cast<int>(std::lround(std::sin(a0) * radius)),
            discX + static_cast<int>(std::lround(std::cos(a1) * radius)),
            discY + static_cast<int>(std::lround(std::sin(a1) * radius)));
      }
    }

    // Split-color center label represents the two independent decks.
    fillCircle(discX, discY, 56, SDL_Color{34, 211, 238, alpha});
    fillCircle(discX, discY, 43, SDL_Color{12, 20, 32, alpha});
    fillCircle(discX, discY, 25, SDL_Color{251, 146, 60, alpha});
    fillCircle(discX, discY, 7, SDL_Color{235, 242, 250, alpha});

    // Tonearm and counterweight.
    SDL_SetRenderDrawColor(renderer_, 251, 146, 60, alpha);
    SDL_RenderDrawLine(renderer_, 812, 132, 812, 174);
    SDL_RenderDrawLine(renderer_, 812, 153, 766, 205);
    SDL_RenderDrawLine(renderer_, 766, 205, 735, 300);
    fillCircle(812, 132, 17, SDL_Color{251, 146, 60, alpha});
    fillCircle(812, 132, 8, SDL_Color{18, 25, 39, alpha});
    fillCircle(735, 300, 6, SDL_Color{235, 242, 250, alpha});

    drawText("CHANNEL A", 352, 270, 2, cyan, 1);
    drawText("CHANNEL B", 928, 270, 2, amber, 1);
    drawText("AUDIO IN MOTION", 640, 488, 4, white, 1);
    drawText("DUAL-DECK MIXING SYSTEM", 640, 540, 2, muted, 1);
    drawText("NINTENDO SWITCH", 640, 582, 1, muted, 1);
  } else {
    // Start screen has its own framed waveform identity and explicit action.
    const int cx = 640;
    const int cy = 248;
    for (int i = 0; i < 48; ++i) {
      const float phase = static_cast<float>(i) * 0.24f + elapsed * 0.7f;
      const int h = 7 + static_cast<int>((0.5f + 0.5f * std::sin(phase)) * 30.0f);
      const int x = 410 + i * 10;
      const SDL_Color c = i < 24 ? cyan : amber;
      SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, static_cast<Uint8>(alpha * 0.72f));
      SDL_Rect bar{x, cy - h, 3, h * 2};
      SDL_RenderFillRect(renderer_, &bar);
    }

    SDL_SetRenderDrawColor(renderer_, cyan.r, cyan.g, cyan.b, alpha);
    SDL_RenderDrawLine(renderer_, 390, cy, 890, cy);
    SDL_SetRenderDrawColor(renderer_, amber.r, amber.g, amber.b, alpha);
    SDL_RenderDrawLine(renderer_, 390, cy + 4, 890, cy + 4);

    SDL_Rect frame{116, 78, 1048, 564};
    SDL_SetRenderDrawColor(renderer_, cyan.r, cyan.g, cyan.b, static_cast<Uint8>(alpha * 0.50f));
    SDL_RenderDrawRect(renderer_, &frame);
    SDL_Rect inner{128, 90, 1024, 540};
    SDL_SetRenderDrawColor(renderer_, amber.r, amber.g, amber.b, static_cast<Uint8>(alpha * 0.25f));
    SDL_RenderDrawRect(renderer_, &inner);

    drawText("NXDECK", 640, 340, 8, white, 1);
    drawText("TWO DECKS. ONE MIX.", 640, 420, 3, cyan, 1);
    drawText("LOCAL LIBRARY  /  INCREMENTAL STREAMING  /  REAL-TIME MIXING", 640, 476, 1, muted, 1);
    drawText("PRESS A TO START", 640, 560, 2, SDL_Color{251, 146, 60, alpha}, 1);
    drawText("AUDIO IS YOURS TO SHAPE", 640, 598, 1, muted, 1);
  }

  // Fade the complete composition, including its typography, to black.
  if (alpha < 255) fillRect({0, 0, kScreenW, kScreenH}, SDL_Color{0, 0, 0, static_cast<Uint8>(255 - alpha)});
  SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
}

void App::draw() {
  if (bootScreen_ != BootScreen::Mixer) {
    acceptInput_ = bootScreen_ == BootScreen::Start;
    drawBootScreen();
    acceptInput_ = true;
    return;
  }
  SDL_SetRenderDrawColor(renderer_, kBg.r, kBg.g, kBg.b, kBg.a);
  SDL_RenderClear(renderer_);

  const bool overlayOpen = showLibrary_ || eqDeck_ >= 0;
  acceptInput_ = !overlayOpen;

  drawTopBar();
  if (handheld_) {
    drawDeckPanel(0, {12, 52, 622, 560}, true);
    drawDeckPanel(1, {646, 52, 622, 560}, true);
    drawHandheldBottom({12, 620, 1256, 92});
  } else {
    drawDeckPanel(0, {16, 48, 440, 376}, false);
    drawMixerPanel({468, 48, 344, 376});
    drawDeckPanel(1, {824, 48, 440, 376}, false);
    drawLibraryPanel({16, 436, 1248, 268});
  }

  if (overlayOpen) {
    acceptInput_ = true;
    if (showLibrary_) drawLibraryOverlay();
    else if (eqDeck_ >= 0) drawEqOverlay();
  }

  acceptInput_ = true;
}

void App::drawTopBar() {
  drawText("NXDECK", 16, 14, 2, kAccentA);
  const char* mode = handheld_ ? "HANDHELD" : "TV MODE";
  SDL_Rect tag{112, 12, handheld_ ? 82 : 68, 20};
  fillRect(tag, kPanelHi);
  strokeRect(tag, kBorder);
  drawText(mode, tag.x + tag.w / 2, tag.y + 6, 1, kTextDim, 1);

  std::string act = std::string("ACTIVE: ") + (activeDeck_ == 0 ? "A" : "B");
  drawText(act, handheld_ ? 210 : 196, 18, 1, activeDeck_ == 0 ? kAccentA : kAccentB);

  SDL_Rect streamModeR{handheld_ ? 258 : 266, 7, 74, 30};
  if (hit(streamModeR)) {
    streamingMode_ = !streamingMode_;
    pointer_.pressed = false;
    setStatus(streamingMode_ ? "STREAM MODE: BOUNDED PCM" : "LOCAL MODE: FULL TRACK");
  }
  drawButton(streamModeR, streamingMode_ ? "STREAM" : "LOCAL",
             streamingMode_ ? kIndigoBg : kPanelHi,
             streamingMode_ ? kIndigoFg : kTextDim, 1);

  const bool hasStatus = !statusMsg_.empty() && SDL_GetTicks64() < statusUntil_;
  const std::string loadStatus = loadingBanner_.empty() ? std::string() : "LOADING: " + loadingBanner_;
  if (handheld_) {
    if (!loadStatus.empty()) drawText(loadStatus, 344, 14, 2, kYellow, 0, 824);
    else if (hasStatus) drawText(statusMsg_, 344, 14, 2, kYellow, 0, 824);
    SDL_Rect exitR{1188, 6, 76, 32};
    if (hit(exitR)) {
      quit_ = true;
      pointer_.pressed = false;
    }
    drawButton(exitR, "EXIT", kPanelHi, kTextDim, 2);
  } else {
    if (!loadStatus.empty()) {
      drawText(loadStatus, 1264, 14, 2, kYellow, 2, 700);
    } else if (hasStatus) {
      drawText(statusMsg_, 1264, 14, 2, kYellow, 2, 700);
    } else {
      drawText("A:LOAD A X:LOAD B L/R:PLAY ZL/ZR:CUE Y:SYNC B:LOOP L+R:STREAM MODE -:DECK +:EXIT", 1264, 18, 1,
               kTextFaint, 2, 700);
    }
  }
  fillRect({0, 44, kScreenW, 1}, kBorder);
}

void App::drawDeckWaveform(int idx, const SDL_Rect& r) {
  fillRect(r, kWaveBg);
  strokeRect(r, kBorder);
  Deck& d = audio_.deck(idx);
  if (audio_.streamSelected(idx)) {
    const int innerX = r.x + 8;
    const int innerY = r.y + 8;
    const int innerW = r.w - 16;
    const bool ready = audio_.streamReady(idx);
    const bool failed = audio_.streamFailed(idx);
    const bool ended = audio_.streamEnded(idx);
    const std::size_t buffered = audio_.streamBufferedFrames(idx);
    const double fill = static_cast<double>(buffered) /
                        static_cast<double>(audio_.streamBufferCapacityFrames());
    drawText(failed ? "STREAM ERROR" : (ended ? "STREAM ENDED" :
             (audio_.streamPlaying(idx) ? "STREAMING PCM" :
             (ready ? "STREAM READY" : "BUFFERING PCM"))),
             r.x + r.w / 2, innerY + 2, 2, failed ? kRed : (ready ? kGreen : kTextDim), 1);
    const SDL_Rect bar{innerX, innerY + r.h / 2 - 5, innerW, 10};
    fillRect(bar, kPanelHi);
    fillRect({bar.x, bar.y, static_cast<int>(static_cast<double>(bar.w) * clampd(fill, 0.0, 1.0)), bar.h}, idx == 0 ? kAccentA : kAccentB);
    char info[64];
    std::snprintf(info, sizeof(info), "%zu / %zu FRAMES", buffered,
                  audio_.streamBufferCapacityFrames());
    drawText(info, r.x + r.w / 2, innerY + r.h - 20, 1, kTextFaint, 1);
    return;
  }
  auto t = d.track();
  if (!t) {
    drawText("LOAD A TRACK", r.x + r.w / 2, r.y + r.h / 2 - 8, 2, kTextFaint, 1);
    return;
  }
  const int innerX = r.x + 4;
  const int innerY = r.y + 4;
  const int innerW = r.w - 8;
  const int innerH = r.h - 8;
  const int cols = innerW / 3;
  if (cols <= 0) return;
  const int n = static_cast<int>(t->peaks.size());
  const double dur = t->duration;
  const double pos = d.positionSeconds();
  const double frac = dur > 0.0 ? clampd(pos / dur, 0.0, 1.0) : 0.0;
  const int playedCols = static_cast<int>(frac * cols);
  const int mid = innerY + innerH / 2;
  const SDL_Color acc = idx == 0 ? kAccentA : kAccentB;

  if (d.loopEnabled() && dur > 0.0) {
    const int x0 = innerX + static_cast<int>(d.loopStartSeconds() / dur * cols) * 3;
    const int x1 = innerX + static_cast<int>(d.loopEndSeconds() / dur * cols) * 3;
    if (x1 > x0) fillRect({x0, innerY, x1 - x0, innerH}, withAlpha(kYellow, 46));
  }

  for (int c = 0; c < cols; ++c) {
    const int b0 = c * n / cols;
    const int b1 = std::max(b0 + 1, (c + 1) * n / cols);
    float pk = 0.0f, lw = 0.0f;
    for (int b = b0; b < b1 && b < n; ++b) {
      if (t->peaks[b] > pk) pk = t->peaks[b];
      if (t->lowPeaks[b] > lw) lw = t->lowPeaks[b];
    }
    if (lw > pk) lw = pk;
    int h = static_cast<int>(pk * innerH * 0.46f);
    if (h < 1) h = 1;
    int lowH = static_cast<int>(lw * innerH * 0.46f);
    if (lowH > h) lowH = h;
    const int cx = innerX + c * 3;
    if (c < playedCols) {
      fillRect({cx, mid - h, 2, 2 * h}, acc);
      if (lowH > 0) fillRect({cx, mid - lowH, 2, 2 * lowH}, SDL_Color{255, 255, 255, 110});
    } else {
      fillRect({cx, mid - h, 2, 2 * h}, withAlpha(acc, 95));
      if (lowH > 0) fillRect({cx, mid - lowH, 2, 2 * lowH}, withAlpha(acc, 210));
    }
  }

  const double cue = d.cuePointSeconds();
  if (cue > 0.0 && dur > 0.0) {
    const int cx = innerX + static_cast<int>(cue / dur * cols) * 3;
    fillRect({cx, r.y + 2, 2, r.h - 4}, kYellow);
  }
  const int px = innerX + static_cast<int>(frac * cols * 3);
  fillRect({px - 1, r.y + 2, 2, r.h - 4}, kWhite);
}

void App::drawDeckPanel(int idx, const SDL_Rect& r, bool hh) {
  Deck& d = audio_.deck(idx);
  const bool streaming = audio_.streamSelected(idx);
  auto track = streaming ? std::shared_ptr<const TrackPcm>{} : d.track();
  const bool has = streaming || static_cast<bool>(track);
  const SDL_Color acc = idx == 0 ? kAccentA : kAccentB;
  const char* name = idx == 0 ? "DECK A" : "DECK B";
  bool playing = streaming ? audio_.streamPlaying(idx) : d.isPlaying();
  const double rate = d.rate();
  bool loopOn = !streaming && d.loopEnabled();
  const double bpm = streaming ? 0.0 : d.effectiveBpm();
  const bool bpmKnown = !streaming && has && d.baseBpm() > 0.0;
  const std::string streamTitle = streaming ? audio_.streamTitle(idx) : std::string();
  const std::string title = streaming ? streamTitle : (track ? track->title : std::string("NO TRACK LOADED"));
  const double position = streaming ? audio_.streamPositionSeconds(idx) : d.positionSeconds();
  const double duration = streaming ? audio_.streamDurationSeconds(idx) : d.duration();
  char buf[128];

  fillRect(r, kPanel);
  strokeRect(r, activeDeck_ == idx ? withAlpha(acc, 180) : kBorder);
  if (activeDeck_ == idx) fillRect({r.x, r.y, r.w, 3}, withAlpha(acc, 220));

  const int pad = 12;
  const int x = r.x + pad;
  const int w = r.w - 2 * pad;
  const int y = r.y;

  if (!hh) {
    // ----- TV / docked deck panel (440 x 376) -----
    drawText(name, x, y + 8, 2, acc);
    if (bpmKnown) std::snprintf(buf, sizeof(buf), "%.1f BPM", bpm);
    else std::snprintf(buf, sizeof(buf), "--.- BPM");
    drawText(buf, x + 108, y + 8, 2, bpmKnown ? kText : kTextFaint, 0, 180);
    std::snprintf(buf, sizeof(buf), "%+.1f%%", (rate - 1.0) * 100.0);
    drawText(buf, x + w, y + 8, 2, std::fabs(rate - 1.0) < 0.0005 ? kTextDim : kText, 2);

    drawText(title, x, y + 34, 2, has ? kText : kTextFaint, 0, w);
    drawText(formatTime(position), x, y + 54, 2, acc);
    drawText("/ " + (duration > 0.0 ? formatTime(duration) : std::string("--:--")), x + 88, y + 54, 2, kTextDim);
    if (loopOn) drawText("LOOP 4", x + w, y + 54, 2, kYellow, 2, 120);

    const int discR = 42;
    const int discCx = x + w - discR;
    const int discCy = y + 114;
    drawDeckWaveform(idx, {x, y + 78, w - 96, 74});
    handlePlatter(idx, discCx, discCy, discR);
    drawPlatter(idx, discCx, discCy, discR);

    const int ty = y + 162;
    const int th = 48;
    SDL_Rect cueR{x, ty, 80, th};
    SDL_Rect playR{x + 84, ty, 130, th};
    SDL_Rect syncR{x + 218, ty, 78, th};
    SDL_Rect backR{x + 300, ty, 56, th};
    SDL_Rect fwdR{x + 360, ty, 56, th};
    if (hit(cueR, has && !streaming)) {
      d.cue();
      pointer_.pressed = false;
    }
    if (hit(playR, has)) {
      if (streaming) {
        const bool ok = playing ? audio_.pauseStream(idx) : audio_.playStream(idx);
        if (!ok && !playing) setStatus(audio_.streamFailed(idx) ? "STREAM DECODE FAILED" :
                                       (audio_.streamEnded(idx) ? "STREAM ENDED - RELOAD TRACK" : "STREAM BUFFERING"));
      } else {
        d.togglePlay();
      }
      pointer_.pressed = false;
    }
    if (hit(syncR, has && !streaming)) {
      syncDeck(idx);
      pointer_.pressed = false;
    }
    if (hit(backR, has && !streaming)) {
      d.nudgeSeek(-10.0);
      pointer_.pressed = false;
    }
    if (hit(fwdR, has && !streaming)) {
      d.nudgeSeek(10.0);
      pointer_.pressed = false;
    }
    drawButton(cueR, "CUE", kCueBg, kCueFg, 2, has && !streaming);
    drawButton(playR, playing ? "PAUSE" : "PLAY", playing ? kGreen : kPlayBg,
               playing ? kOnGreen : kGreen, 2, has);
    drawButton(syncR, "SYNC", kIndigoBg, kIndigoFg, 2, has && !streaming);
    drawButton(backR, "-10s", kPanelHi, kText, 2, has && !streaming);
    drawButton(fwdR, "+10s", kPanelHi, kText, 2, has && !streaming);

    // Pitch slider
    drawText("PITCH", x, y + 232, 1, kTextDim);
    SDL_Rect pr{x + 52, y + 220, 278, 30};
    float pe = deckPitchT(d.rate());
    if (slider(SID_PITCH_A + idx, pr, pe, false, has)) d.setRate(kPitchMin + pe * (kPitchMax - kPitchMin));
    drawSlider(pr, deckPitchT(d.rate()), false, acc, has);
    SDL_Rect zeroR{x + 338, y + 220, 78, 30};
    if (hit(zeroR, has)) {
      d.setRate(1.0);
      pointer_.pressed = false;
    }
    drawButton(zeroR, "0%", kPanelHi, kTextDim, 2, has);

    // Cue point
    drawText(streaming ? "CUE DISABLED" : (std::string("CUE ") + formatTime(d.cuePointSeconds())), x, y + 272, 2,
             has ? kText : kTextFaint, 0, 280);
    SDL_Rect setCueR{x + 300, y + 262, 116, 34};
    if (hit(setCueR, has && !streaming)) {
      d.setCuePointHere();
      pointer_.pressed = false;
      setStatus(std::string("CUE ") + (idx == 0 ? "A" : "B") + " = " + formatTime(d.cuePointSeconds()));
    }
    drawButton(setCueR, "SET CUE", kPanelHi, kYellow, 2, has && !streaming);

    // BPM fix + loop
    SDL_Rect halfR{x, y + 316, 72, 30};
    SDL_Rect dblR{x + 78, y + 316, 104, 30};
    SDL_Rect loopR{x + 188, y + 316, 86, 30};
    if (hit(halfR, has && bpmKnown)) {
      d.halveBpm();
      pointer_.pressed = false;
    }
    if (hit(dblR, has && bpmKnown)) {
      d.doubleBpm();
      pointer_.pressed = false;
    }
    if (hit(loopR, has && !streaming)) {
      d.toggleLoop4();
      loopOn = d.loopEnabled();
      pointer_.pressed = false;
    }
    drawButton(halfR, "HALF", kPanelHi, kText, 2, has && bpmKnown);
    drawButton(dblR, "DOUBLE", kPanelHi, kText, 2, has && bpmKnown);
    drawButton(loopR, "LOOP 4", loopOn ? kYellow : kPanelHi, loopOn ? kOnYellow : kTextDim, 2, has && !streaming);
    return;
  }

  // ----- Handheld deck panel (622 x 560) -----
  drawText(name, x, y + 10, 3, acc);
  if (bpmKnown) std::snprintf(buf, sizeof(buf), "%.1f BPM", bpm);
  else std::snprintf(buf, sizeof(buf), "--.- BPM");
  drawText(buf, x + 160, y + 10, 3, bpmKnown ? kText : kTextFaint, 0, 260);
  std::snprintf(buf, sizeof(buf), "%+.1f%%", (rate - 1.0) * 100.0);
  drawText(buf, x + w, y + 10, 3, std::fabs(rate - 1.0) < 0.0005 ? kTextDim : kText, 2);

  drawText(title, x, y + 44, 3, has ? kText : kTextFaint, 0, w);
  drawText(formatTime(position), x, y + 74, 2, acc);
  drawText("/ " + (duration > 0.0 ? formatTime(duration) : std::string("--:--")), x + 88, y + 74, 2, kTextDim);
  if (loopOn) drawText("LOOP 4", x + w, y + 74, 2, kYellow, 2, 120);

  const int discR = 87;
  const int discCx = x + discR;
  const int discCy = y + 100 + discR;
  drawDeckWaveform(idx, {x + 186, y + 100, w - 186, 174});
  handlePlatter(idx, discCx, discCy, discR);
  drawPlatter(idx, discCx, discCy, discR);

  const int ty = y + 286;
  const int th = 72;
  SDL_Rect cueR{x, ty, 150, th};
  SDL_Rect playR{x + 164, ty, 250, th};
  SDL_Rect syncR{x + 428, ty, 170, th};
  if (hit(cueR, has && !streaming)) {
    d.cue();
    pointer_.pressed = false;
  }
  if (hit(playR, has)) {
    if (streaming) {
      const bool ok = playing ? audio_.pauseStream(idx) : audio_.playStream(idx);
      if (!ok && !playing) setStatus(audio_.streamFailed(idx) ? "STREAM DECODE FAILED" : "STREAM BUFFERING");
    } else {
      d.togglePlay();
    }
    pointer_.pressed = false;
  }
  if (hit(syncR, has && !streaming)) {
    syncDeck(idx);
    pointer_.pressed = false;
  }
  drawButton(cueR, "CUE", kCueBg, kCueFg, 3, has && !streaming);
  drawButton(playR, playing ? "PAUSE" : "PLAY", playing ? kGreen : kPlayBg,
             playing ? kOnGreen : kGreen, 3, has);
  drawButton(syncR, "SYNC", kIndigoBg, kIndigoFg, 3, has && !streaming);

  const int sy = y + 370;
  const int sh = 46;
  SDL_Rect backR{x, sy, 136, sh};
  SDL_Rect fwdR{x + 144, sy, 136, sh};
  SDL_Rect setCueR{x + 288, sy, 160, sh};
  SDL_Rect loopR{x + 456, sy, 142, sh};
  if (hit(backR, has && !streaming)) {
    d.nudgeSeek(-10.0);
    pointer_.pressed = false;
  }
  if (hit(fwdR, has && !streaming)) {
    d.nudgeSeek(10.0);
    pointer_.pressed = false;
  }
  if (hit(setCueR, has && !streaming)) {
    d.setCuePointHere();
    pointer_.pressed = false;
    setStatus(std::string("CUE ") + (idx == 0 ? "A" : "B") + " = " + formatTime(d.cuePointSeconds()));
  }
  if (hit(loopR, has && !streaming)) {
    d.toggleLoop4();
    loopOn = d.loopEnabled();
    pointer_.pressed = false;
  }
  drawButton(backR, "-10s", kPanelHi, kText, 2, has && !streaming);
  drawButton(fwdR, "+10s", kPanelHi, kText, 2, has && !streaming);
  drawButton(setCueR, "SET CUE", kPanelHi, kYellow, 2, has && !streaming);
  drawButton(loopR, "LOOP 4", loopOn ? kYellow : kPanelHi, loopOn ? kOnYellow : kTextDim, 2, has && !streaming);

  drawText("PITCH", x, y + 442, 2, kTextDim);
  SDL_Rect pr{x + 88, y + 428, 424, 44};
  float pe = deckPitchT(d.rate());
  if (slider(SID_HH_PITCH_A + idx, pr, pe, false, has)) d.setRate(kPitchMin + pe * (kPitchMax - kPitchMin));
  drawSlider(pr, deckPitchT(d.rate()), false, acc, has);
  SDL_Rect zeroR{x + 520, y + 428, 78, 44};
  if (hit(zeroR, has)) {
    d.setRate(1.0);
    pointer_.pressed = false;
  }
  drawButton(zeroR, "0%", kPanelHi, kTextDim, 2, has);

  const int by = y + 480;
  const int bh = 44;
  SDL_Rect halfR{x, by, 140, bh};
  SDL_Rect dblR{x + 149, by, 170, bh};
  SDL_Rect eqR{x + 328, by, 120, bh};
  SDL_Rect libR{x + 457, by, 141, bh};
  if (hit(halfR, has && bpmKnown)) {
    d.halveBpm();
    pointer_.pressed = false;
  }
  if (hit(dblR, has && bpmKnown)) {
    d.doubleBpm();
    pointer_.pressed = false;
  }
  bool eqOpen = eqDeck_ == idx;
  if (hit(eqR, has)) {
    eqDeck_ = eqOpen ? -1 : idx;
    eqOpen = eqDeck_ == idx;
    showLibrary_ = false;
    pointer_.pressed = false;
  }
  if (hit(libR)) {
    showLibrary_ = true;
    eqDeck_ = -1;
    pointer_.pressed = false;
  }
  drawButton(halfR, "HALF BPM", kPanelHi, kText, 2, has && bpmKnown);
  drawButton(dblR, "DOUBLE BPM", kPanelHi, kText, 2, has && bpmKnown);
  drawButton(eqR, "EQ", eqOpen ? acc : kPanelHi, eqOpen ? kOnGreen : kText, 2, has);
  drawButton(libR, "LIBRARY", kPanelHi, kText, 2, true);
}

void App::drawMixerPanel(const SDL_Rect& r) {
  fillRect(r, kPanel);
  strokeRect(r, kBorder);
  const int stripX[2] = {r.x + 8, r.x + 176};
  const char* labels[4] = {"LO", "MID", "HI", "VOL"};
  const int sliderW = 30;
  const int gap = 6;
  char buf[32];

  for (int idx = 0; idx < 2; ++idx) {
    Deck& d = audio_.deck(idx);
    const SDL_Color acc = idx == 0 ? kAccentA : kAccentB;
    const int sx = stripX[idx];
    drawText(idx == 0 ? "CH A" : "CH B", sx + 2, r.y + 8, 2, acc);

    for (int j = 0; j < 4; ++j) {
      const int xs = sx + 11 + j * (sliderW + gap);
      const SDL_Rect sr{xs, r.y + 62, sliderW, 140};
      const int id = SID_MIX + idx * 10 + j;
      drawText(labels[j], xs + sliderW / 2, r.y + 208, 1, j == 3 ? kText : kTextDim, 1);
      if (j < 3) {
        float db = j == 0 ? d.eqLowDb() : (j == 1 ? d.eqMidDb() : d.eqHighDb());
        float t = clampf((db + kEqRangeDb) / (2.0f * kEqRangeDb), 0.0f, 1.0f);
        if (slider(id, sr, t, true, true)) {
          const float ndb = (t - 0.5f) * 2.0f * kEqRangeDb;
          if (j == 0) d.setEq(ndb, d.eqMidDb(), d.eqHighDb());
          else if (j == 1) d.setEq(d.eqLowDb(), ndb, d.eqHighDb());
          else d.setEq(d.eqLowDb(), d.eqMidDb(), ndb);
        }
        db = j == 0 ? d.eqLowDb() : (j == 1 ? d.eqMidDb() : d.eqHighDb());
        t = clampf((db + kEqRangeDb) / (2.0f * kEqRangeDb), 0.0f, 1.0f);
        drawSlider(sr, t, true, acc, true);
        const int iv = static_cast<int>(std::lround(db));
        if (iv == 0) std::snprintf(buf, sizeof(buf), "0");
        else std::snprintf(buf, sizeof(buf), "%+d", iv);
        drawText(buf, xs + sliderW / 2, r.y + 42, 1, kTextDim, 1);
      } else {
        float t = d.volume();
        if (slider(id, sr, t, true, true)) d.setVolume(t);
        drawSlider(sr, d.volume(), true, acc, true);
        std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(std::lround(d.volume() * 100.0f)));
        drawText(buf, xs + sliderW / 2, r.y + 42, 1, kTextDim, 1);
      }
    }
  }

  // Crossfader
  drawText("CROSSFADER", r.x + r.w / 2, r.y + 226, 1, kTextDim, 1);
  SDL_Rect xr{r.x + 34, r.y + 242, r.w - 68, 34};
  float xt = (audio_.crossfader() + 1.0f) * 0.5f;
  if (slider(SID_XFADE, xr, xt, false, true)) audio_.setCrossfader(xt * 2.0f - 1.0f);
  drawSlider(xr, (audio_.crossfader() + 1.0f) * 0.5f, false, kText, true);
  drawText("A", r.x + 10, r.y + 250, 2, kAccentA);
  drawText("B", r.x + r.w - 10, r.y + 250, 2, kAccentB, 2);

  // Master meter
  drawText("MASTER", r.x + 34, r.y + 294, 1, kTextDim);
  const float pk = audio_.masterPeak();
  const float level = std::sqrt(clampf(pk, 0.0f, 1.0f));
  const SDL_Color mcol = pk > 0.95f ? kRed : (pk > 0.75f ? kYellow : kGreen);
  for (int ch = 0; ch < 2; ++ch) {
    SDL_Rect bar{r.x + 34, r.y + 310 + ch * 20, r.w - 58, 12};
    fillRect(bar, kTrackBg);
    strokeRect(bar, kBorder);
    const int fw = static_cast<int>(bar.w * level);
    if (fw > 0) fillRect({bar.x, bar.y, fw, bar.h}, mcol);
    drawText(ch == 0 ? "L" : "R", r.x + 16, r.y + 312 + ch * 20, 1, kTextFaint);
  }
}

void App::drawHandheldBottom(const SDL_Rect& r) {
  fillRect(r, kPanel);
  strokeRect(r, kBorder);
  Deck& a = audio_.deck(0);
  Deck& b = audio_.deck(1);
  char buf[48];

  std::snprintf(buf, sizeof(buf), "VOL A %d%%", static_cast<int>(std::lround(a.volume() * 100.0f)));
  drawText(buf, r.x + 16, r.y + 12, 2, kAccentA);
  SDL_Rect ar{r.x + 16, r.y + 44, 300, 32};
  float at = a.volume();
  if (slider(SID_HH_VOLA, ar, at, false, true)) a.setVolume(at);
  drawSlider(ar, a.volume(), false, kAccentA, true);

  std::snprintf(buf, sizeof(buf), "VOL B %d%%", static_cast<int>(std::lround(b.volume() * 100.0f)));
  drawText(buf, r.x + r.w - 16, r.y + 12, 2, kAccentB, 2);
  SDL_Rect br{r.x + r.w - 16 - 300, r.y + 44, 300, 32};
  float bt = b.volume();
  if (slider(SID_HH_VOLB, br, bt, false, true)) b.setVolume(bt);
  drawSlider(br, b.volume(), false, kAccentB, true);

  drawText("CROSSFADER", r.x + r.w / 2, r.y + 12, 2, kTextDim, 1);
  SDL_Rect xr{r.x + r.w / 2 - 150, r.y + 42, 300, 36};
  float xt = (audio_.crossfader() + 1.0f) * 0.5f;
  if (slider(SID_HH_XFADE, xr, xt, false, true)) audio_.setCrossfader(xt * 2.0f - 1.0f);
  drawSlider(xr, (audio_.crossfader() + 1.0f) * 0.5f, false, kText, true);
  drawText("A", xr.x - 26, r.y + 52, 2, kAccentA);
  drawText("B", xr.x + xr.w + 10, r.y + 52, 2, kAccentB);
}

void App::drawLibraryPanel(const SDL_Rect& r) {
  fillRect(r, kPanel);
  strokeRect(r, kBorder);
  drawText("LIBRARY", r.x + 12, r.y + 10, 2, kAccentA);
  char cnt[48];
  std::snprintf(cnt, sizeof(cnt), "%d TRACKS", static_cast<int>(library_.size()));
  drawText(cnt, r.x + 130, r.y + 10, 2, kTextDim, 0, 190);
  drawText("sdmc:/switch/nxdeck/music/", r.x + 326, r.y + 14, 1, kTextFaint, 0, r.w - 326 - 230);

  SDL_Rect reloadR{r.x + r.w - 12 - 112, r.y + 6, 112, 28};
  SDL_Rect upR{reloadR.x - 6 - 52, reloadR.y, 52, 28};
  SDL_Rect dnR{upR.x - 6 - 52, upR.y, 52, 28};
  if (hit(reloadR)) {
    reloadLibrary();
    setStatus("LIBRARY RELOADED");
    pointer_.pressed = false;
  }
  if (hit(upR)) {
    moveSelection(-8);
    pointer_.pressed = false;
  }
  if (hit(dnR)) {
    moveSelection(8);
    pointer_.pressed = false;
  }
  drawButton(reloadR, "RELOAD", kPanelHi, kText, 2);
  drawButton(upR, "UP", kPanelHi, kText, 2);
  drawButton(dnR, "DN", kPanelHi, kText, 2);

  drawLibraryList({r.x + 8, r.y + 44, r.w - 16, r.h - 52}, 24, 2, 2, false);
}

void App::drawLibraryList(const SDL_Rect& area, int rowH, int gap, int textScale, bool bigButtons) {
  fillRect(area, kListBg);
  strokeRect(area, kBorder);
  const int step = rowH + gap;
  const int visible = std::max(1, (area.h + gap) / step);
  const int n = static_cast<int>(library_.size());

  if (n == 0) {
    drawText("NO MUSIC FOUND", area.x + area.w / 2, area.y + area.h / 2 - 40, 3, kTextDim, 1);
    drawText("Copy audio files to:", area.x + area.w / 2, area.y + area.h / 2 + 4, 2, kTextDim, 1);
    drawText("sdmc:/switch/nxdeck/music/", area.x + area.w / 2, area.y + area.h / 2 + 34, 3, kAccentA, 1);
    return;
  }

  const int maxScroll = std::max(0, n - visible);
  if (selected_ < scroll_) scroll_ = selected_;
  if (selected_ >= scroll_ + visible) scroll_ = selected_ - visible + 1;
  scroll_ = std::max(0, std::min(scroll_, maxScroll));

  const int bw = bigButtons ? 112 : 44;
  const int bh = bigButtons ? rowH - 8 : rowH - 4;

  // Press handling: per-row load buttons, row selection, drag start.
  if (acceptInput_ && pointer_.pressed && pointIn(area, pointer_.x, pointer_.y)) {
    for (int i = 0; i < visible; ++i) {
      const int idx = scroll_ + i;
      if (idx >= n) break;
      const SDL_Rect row{area.x + 4, area.y + 4 + i * step, area.w - 8, rowH};
      const SDL_Rect bB{row.x + row.w - 6 - bw, row.y + (rowH - bh) / 2, bw, bh};
      const SDL_Rect bA{bB.x - 6 - bw, bB.y, bw, bh};
      if (pointIn(bA, pointer_.x, pointer_.y)) {
        requestLoad(0, library_[idx]);
        pointer_.pressed = false;
        listDragging_ = false;
        if (handheld_) showLibrary_ = false;
        break;
      }
      if (pointIn(bB, pointer_.x, pointer_.y)) {
        requestLoad(1, library_[idx]);
        pointer_.pressed = false;
        listDragging_ = false;
        if (handheld_) showLibrary_ = false;
        break;
      }
      if (pointIn(row, pointer_.x, pointer_.y)) {
        selected_ = idx;
        listDragging_ = true;
        listDragStartY_ = pointer_.y;
        listDragStartScroll_ = scroll_;
        pointer_.pressed = false;
        break;
      }
    }
  }

  if (listDragging_) {
    if (!pointer_.down) {
      listDragging_ = false;
    } else {
      const float dy = listDragStartY_ - pointer_.y;
      if (std::fabs(dy) > step * 0.7f) {
        scroll_ = std::max(0, std::min(maxScroll, listDragStartScroll_ + static_cast<int>(std::lround(dy / step))));
      }
    }
  }

  for (int i = 0; i < visible; ++i) {
    const int idx = scroll_ + i;
    if (idx >= n) break;
    const SDL_Rect row{area.x + 4, area.y + 4 + i * step, area.w - 8, rowH};
    const bool sel = (idx == selected_);
    if (sel) {
      fillRect(row, kRowSel);
      fillRect({row.x, row.y, 3, row.h}, kRowSelBar);
    }
    char num[12];
    std::snprintf(num, sizeof(num), "%02d", idx + 1);
    drawText(num, row.x + 8, row.y + (rowH - 8) / 2, 1, sel ? kText : kTextFaint);

    const int tx = row.x + 34;
    const SDL_Rect bB{row.x + row.w - 6 - bw, row.y + (rowH - bh) / 2, bw, bh};
    const SDL_Rect bA{bB.x - 6 - bw, bB.y, bw, bh};
    const int titleMaxPx = bA.x - 8 - tx;
    drawText(trackDisplayName(library_[idx]), tx, row.y + (rowH - 8 * textScale) / 2, textScale,
             sel ? kWhite : kText, 0, titleMaxPx);
    drawButton(bA, bigButtons ? "LOAD A" : "A", SDL_Color{14, 70, 86, 255}, kAccentA, 2, true);
    drawButton(bB, bigButtons ? "LOAD B" : "B", SDL_Color{92, 48, 22, 255}, kAccentB, 2, true);
    if (i + 1 < visible && idx + 1 < n) {
      fillRect({row.x + 8, row.y + rowH + gap / 2, row.w - 16, 1}, withAlpha(kBorder, 110));
    }
  }

  if (n > visible && maxScroll > 0) {
    const int thumbH = std::max(18, area.h * visible / n);
    const int trackH = area.h - 8 - thumbH;
    const int thumbY = area.y + 4 + static_cast<int>(trackH * (static_cast<float>(scroll_) / maxScroll));
    fillRect({area.x + area.w - 5, thumbY, 3, thumbH}, kTextFaint);
  }
}

void App::drawLibraryOverlay() {
  fillRect({0, 0, kScreenW, kScreenH}, kBg);
  fillRect({16, 16, 1248, 688}, kPanel);
  strokeRect({16, 16, 1248, 688}, kBorder);
  drawText("LIBRARY", 36, 30, 3, kAccentA);
  char cnt[48];
  std::snprintf(cnt, sizeof(cnt), "%d TRACKS", static_cast<int>(library_.size()));
  drawText(cnt, 232, 38, 2, kTextDim);
  drawText("sdmc:/switch/nxdeck/music/", 232, 58, 1, kTextFaint);

  SDL_Rect closeR{1244 - 100, 26, 100, 40};
  SDL_Rect reloadR{closeR.x - 8 - 128, 26, 128, 40};
  SDL_Rect upR{reloadR.x - 8 - 58, 26, 58, 40};
  SDL_Rect dnR{upR.x - 6 - 58, 26, 58, 40};
  if (hit(closeR)) {
    showLibrary_ = false;
    pointer_.pressed = false;
    return;
  }
  if (hit(reloadR)) {
    reloadLibrary();
    setStatus("LIBRARY RELOADED");
    pointer_.pressed = false;
  }
  if (hit(upR)) {
    moveSelection(-11);
    pointer_.pressed = false;
  }
  if (hit(dnR)) {
    moveSelection(11);
    pointer_.pressed = false;
  }
  drawButton(closeR, "CLOSE", kPanelHi, kText, 2);
  drawButton(reloadR, "RELOAD", kPanelHi, kText, 2);
  drawButton(upR, "UP", kPanelHi, kText, 2);
  drawButton(dnR, "DN", kPanelHi, kText, 2);

  drawLibraryList({32, 78, 1216, 540}, 44, 4, 2, true);
  if (!loadingBanner_.empty()) {
    drawText("LOADING: " + loadingBanner_, 36, 648, 2, kYellow, 0, 1240);
  } else {
    drawText("Tap a track, then LOAD A or LOAD B. Drag to scroll.  B: close", 36, 648, 2, kTextDim);
  }
}

void App::drawEqOverlay() {
  fillRect({0, 0, kScreenW, kScreenH}, SDL_Color{0, 0, 0, 150});
  const SDL_Rect p{340, 160, 600, 400};
  fillRect(p, kPanel);
  strokeRect(p, kBorder);
  Deck& d = audio_.deck(eqDeck_);
  const SDL_Color acc = eqDeck_ == 0 ? kAccentA : kAccentB;
  drawText(std::string("EQUALIZER - DECK ") + (eqDeck_ == 0 ? "A" : "B"), p.x + 24, p.y + 20, 3, acc, 0,
           p.w - 48);

  const char* labels[3] = {"LOW", "MID", "HIGH"};
  float dbs[3] = {d.eqLowDb(), d.eqMidDb(), d.eqHighDb()};
  for (int j = 0; j < 3; ++j) {
    const int ry = p.y + 84 + j * 60;
    drawText(labels[j], p.x + 24, ry + 12, 2, kText);
    SDL_Rect sr{p.x + 112, ry, 380, 40};
    float t = clampf((dbs[j] + kEqRangeDb) / (2.0f * kEqRangeDb), 0.0f, 1.0f);
    if (slider(SID_EQ_OVERLAY + j, sr, t, false, true)) {
      dbs[j] = (t - 0.5f) * 2.0f * kEqRangeDb;
      d.setEq(dbs[0], dbs[1], dbs[2]);
    }
    const float tNow = clampf((dbs[j] + kEqRangeDb) / (2.0f * kEqRangeDb), 0.0f, 1.0f);
    drawSlider(sr, tNow, false, acc, true);
    char vb[16];
    const int iv = static_cast<int>(std::lround(dbs[j]));
    if (iv == 0) std::snprintf(vb, sizeof(vb), "0 dB");
    else std::snprintf(vb, sizeof(vb), "%+d dB", iv);
    drawText(vb, p.x + p.w - 24, ry + 12, 2, kTextDim, 2);
  }

  SDL_Rect resetR{p.x + 24, p.y + 280, 180, 44};
  SDL_Rect closeR{p.x + p.w - 24 - 160, p.y + 280, 160, 44};
  if (hit(resetR)) {
    d.setEq(0.0f, 0.0f, 0.0f);
    pointer_.pressed = false;
  }
  if (hit(closeR)) {
    eqDeck_ = -1;
    pointer_.pressed = false;
  }
  drawButton(resetR, "RESET", kPanelHi, kYellow, 2);
  drawButton(closeR, "CLOSE", kPanelHi, kText, 2);
}

}  // namespace nx
