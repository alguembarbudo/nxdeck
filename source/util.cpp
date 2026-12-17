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
  std::string ext = lowerAscii(fileExtension(path));
  for (const char* e : exts) {
    if (ext == e) return true;
  }
  return false;
}

void scanRecursive(const std::string& dir, std::vector<std::string>& out, int depth) {
  if (depth > 8 || out.size() >= 4000) return;
  DIR* d = opendir(dir.c_str());
  if (!d) return;
  while (dirent* ent = readdir(d)) {
    if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
    if (ent->d_name[0] == '.') continue;
    std::string full = dir;
    if (!full.empty() && full.back() != '/' && full.back() != '\\') full += '/';
    full += ent->d_name;
    struct stat st;
    if (stat(full.c_str(), &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      scanRecursive(full, out, depth + 1);
    } else if (isSupportedAudioFile(full)) {
      out.push_back(full);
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
  std::vector<std::string> files;
  scanRecursive(dir, files, 0);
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
