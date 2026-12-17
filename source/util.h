#pragma once

#include <cstdarg>
#include <cstdint>
#include <string>
#include <vector>

namespace nx {

// Base directory for user data (music, logs). On Switch this is
// sdmc:/switch/nxdeck. On host builds it can be overridden with NXDECK_HOME.
std::string baseDir();
std::string musicDir();
std::string logPath();

void ensureBaseDirs();
void logInit();
void logMsg(const char* fmt, ...);
void logShutdown();

// Recursively collects supported audio files under dir, sorted by name.
std::vector<std::string> scanAudioFiles(const std::string& dir);
bool isSupportedAudioFile(const std::string& path);

std::string fileStem(const std::string& path);
std::string fileExtension(const std::string& path);
std::string formatTime(double seconds);
std::string sanitizeForDisplay(const std::string& text);

inline float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}
inline double clampd(double v, double lo, double hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

}  // namespace nx
