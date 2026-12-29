#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "pcm_stream_buffer.h"

namespace nx {

struct StreamDecodeResult {
  bool ok = false;
  bool cancelled = false;
  std::uint64_t framesDecoded = 0;
  double durationSeconds = 0.0;
  std::string title;
  std::string error;
};

// Incrementally decodes a local audio file through FFmpeg into a bounded PCM
// stream. The caller must run this on a worker thread: this function can wait
// when the ring is full. The audio callback only calls PcmStreamBuffer::pull().
StreamDecodeResult decodeFileToPcmStream(const std::string& path,
                                         PcmStreamBuffer<>& output,
                                         const std::atomic<std::uint32_t>* cancel = nullptr,
                                         std::atomic<std::uint32_t>* durationMilliseconds = nullptr,
                                         std::uint64_t startFrame = 0);

}  // namespace nx
