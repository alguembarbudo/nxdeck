#include "util.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <initializer_list>
#include <mutex>
#include <sys/stat.h>
#include <sys/types.h>

namespace nx {

namespace {

std::mutex g_logMutex;
FILE* g_logFile = nullptr;

std::string lowerAscii(const std::string& s) {
  std::string out = s;
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

bool hasExtension(const std::string& path, std::initializer_list<const char*> exts) {
  // fileExtension() returns the extension without the leading dot (e.g. "mp3"),
  // so normalize the list entries here: accept both "mp3" and ".mp3".
  std::string ext = lowerAscii(fileExtension(path));
  if (ext.empty()) return false;
  for (const char* e : exts) {
    while (*e == '.') ++e;
    if (ext == e) return true;
  }
  return false;
}

std::string joinPath(const std::string& dir, const char* name) {
  std::string full = dir;
  if (!full.empty() && full.back() != '/' && full.back() != '\\') full += '/';
  full += name;
  return full;
}

struct ScanStats {
  int dirs = 0;
  int entries = 0;
  int statFailures = 0;
};

void scanRecursive(const std::string& dir, std::vector<std::string>& out, int depth, ScanStats& stats) {
  if (depth > 8 || out.size() >= 4000) return;
  errno = 0;
  DIR* d = opendir(dir.c_str());
  if (!d) {
    logMsg("scan: opendir FAILED dir='%s' errno=%d", dir.c_str(), errno);
    return;
  }
  ++stats.dirs;
  int logged = 0;
  while (dirent* ent = readdir(d)) {
    if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
    if (ent->d_name[0] == '.') continue;
    const std::string full = joinPath(dir, ent->d_name);
    struct stat st;
    errno = 0;
    if (stat(full.c_str(), &st) != 0) {
      ++stats.statFailures;
      if (logged < 16) {
        logMsg("scan: stat FAILED '%s' errno=%d", full.c_str(), errno);
        ++logged;
      }
      continue;
    }
    ++stats.entries;
    if (S_ISDIR(st.st_mode)) {
      scanRecursive(full, out, depth + 1, stats);
    } else if (isSupportedAudioFile(full)) {
      logMsg("scan: found '%s'", full.c_str());
      out.push_back(full);
    } else if (logged < 16) {
      logMsg("scan: ignored '%s' (ext='%s' mode=%o)", full.c_str(), fileExtension(full).c_str(),
             static_cast<unsigned>(st.st_mode));
      ++logged;
    }
  }
  closedir(d);
}

}  // namespace

std::string baseDir() {
#ifdef __SWITCH__
  return "sdmc:/switch/nxdeck";
#else
  const char* env = std::getenv("NXDECK_HOME");
  if (env && *env) return std::string(env);
  return "./nxdeck_home";
#endif
}

std::string musicDir() { return baseDir() + "/music"; }
std::string logPath() { return baseDir() + "/nxdeck.log"; }

void ensureBaseDirs() {
  const std::string base = baseDir();
  ::mkdir(base.c_str(), 0777);
  ::mkdir(musicDir().c_str(), 0777);
}

void logDirDiagnostics() {
  auto report = [](const char* label, const std::string& p) {
    struct stat st;
    errno = 0;
    const int r = stat(p.c_str(), &st);
    if (r == 0) {
      logMsg("dirs: %s '%s' stat ok (%s) mode=%o", label, p.c_str(),
             S_ISDIR(st.st_mode) ? "dir" : "not-dir", static_cast<unsigned>(st.st_mode));
    } else {
      logMsg("dirs: %s '%s' stat FAILED errno=%d", label, p.c_str(), errno);
    }
    errno = 0;
    DIR* d = opendir(p.c_str());
    if (d) {
      closedir(d);
      logMsg("dirs: %s '%s' opendir OK", label, p.c_str());
    } else {
      logMsg("dirs: %s '%s' opendir FAILED errno=%d", label, p.c_str(), errno);
    }
  };
  report("base", baseDir());
  report("music", musicDir());
#ifdef __SWITCH__
  report("switch-root", "sdmc:/switch");
#endif
}

void logInit() {
  ensureBaseDirs();
  std::lock_guard<std::mutex> lock(g_logMutex);
  if (!g_logFile) {
    g_logFile = std::fopen(logPath().c_str(), "w");
    if (g_logFile) {
      std::fprintf(g_logFile, "NXDeck log started\n");
      std::fflush(g_logFile);
    }
  }
}

void logMsg(const char* fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);

  std::lock_guard<std::mutex> lock(g_logMutex);
  std::fprintf(stdout, "%s\n", buf);
  std::fflush(stdout);
  if (g_logFile) {
    std::fprintf(g_logFile, "%s\n", buf);
    std::fflush(g_logFile);
  }
}

void logShutdown() {
  std::lock_guard<std::mutex> lock(g_logMutex);
  if (g_logFile) {
    std::fclose(g_logFile);
    g_logFile = nullptr;
  }
}

bool isSupportedAudioFile(const std::string& path) {
  return hasExtension(path, {".mp3", ".flac", ".wav", ".ogg", ".oga", ".opus", ".m4a", ".aac", ".aiff", ".aif"});
}

std::vector<std::string> scanAudioFiles(const std::string& dir) {
  std::vector<std::string> candidates;
  auto addCandidate = [&candidates](const std::string& p) {
    if (p.empty()) return;
    std::string norm = p;
    while (norm.size() > 1 && (norm.back() == '/' || norm.back() == '\\')) norm.pop_back();
    for (const auto& c : candidates) {
      if (lowerAscii(c) == lowerAscii(norm)) return;
    }
    candidates.push_back(norm);
  };
  addCandidate(dir);
#ifdef __SWITCH__
  // Forgiving fallbacks while diagnosing SD layouts: the primary music folder
  // is still sdmc:/switch/nxdeck/music, but also pick up tracks placed in
  // other common spots so the app is usable even if the user put them elsewhere.
  addCandidate("sdmc:/switch/nxdeck/music");
  addCandidate("sdmc:/switch/nxdeck");
  addCandidate("sdmc:/switch/music");
  addCandidate("sdmc:/nxdeck/music");
  addCandidate("sdmc:/nxdeck");
  addCandidate("sdmc:/music");
#endif

  std::vector<std::string> files;
  for (const auto& c : candidates) {
    const size_t before = files.size();
    ScanStats stats;
    scanRecursive(c, files, 0, stats);
    logMsg("scan: candidate '%s': %d dirs, %d entries, %d stat failures, %d audio files",
           c.c_str(), stats.dirs, stats.entries, stats.statFailures,
           static_cast<int>(files.size() - before));
  }

  // Deduplicate (same file reached through overlapping candidate roots).
  std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) {
    return lowerAscii(a) < lowerAscii(b);
  });
  files.erase(std::unique(files.begin(), files.end(),
                          [](const std::string& a, const std::string& b) {
                            return lowerAscii(a) == lowerAscii(b);
                          }),
              files.end());

  std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) {
    std::string la = lowerAscii(fileStem(a));
    std::string lb = lowerAscii(fileStem(b));
    if (la != lb) return la < lb;
    return lowerAscii(a) < lowerAscii(b);
  });
  return files;
}

std::string fileStem(const std::string& path) {
  size_t slash = path.find_last_of("/\\");
  std::string name = (slash == std::string::npos) ? path : path.substr(slash + 1);
  size_t dot = name.find_last_of('.');
  if (dot != std::string::npos && dot > 0) name = name.substr(0, dot);
  return name;
}

std::string fileExtension(const std::string& path) {
  size_t slash = path.find_last_of("/\\");
  size_t dot = path.find_last_of('.');
  if (dot == std::string::npos) return "";
  if (slash != std::string::npos && dot < slash) return "";
  std::string ext = path.substr(dot + 1);
  for (char& c : ext) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return ext;
}

std::string formatTime(double seconds) {
  if (seconds < 0.0 || seconds != seconds) seconds = 0.0;
  int total = static_cast<int>(seconds + 0.5);
  int h = total / 3600;
  int m = (total / 60) % 60;
  int s = total % 60;
  char buf[32];
  if (h > 0) {
    std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", h, m, s);
  } else {
    std::snprintf(buf, sizeof(buf), "%02d:%02d", m, s);
  }
  return std::string(buf);
}

std::string sanitizeForDisplay(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text) {
    if (c >= 32 && c < 127) {
      out.push_back(static_cast<char>(c));
    } else if (c == '\t' || c == '\n' || c == '\r') {
      out.push_back(' ');
    }
  }
  return out;
}

}  // namespace nx
