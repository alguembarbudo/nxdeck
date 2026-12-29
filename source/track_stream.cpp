#include "track_stream.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <SDL.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
}

namespace nx {
namespace {

constexpr int kOutputSampleRate = 48000;
constexpr int kAvioBufferSize = 32 * 1024;

bool isCancelled(const std::atomic<std::uint32_t>* cancel) noexcept {
  return cancel != nullptr && cancel->load(std::memory_order_acquire) != 0;
}

std::string avError(int error) {
  char buffer[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(error, buffer, sizeof(buffer));
  return std::string(buffer);
}

std::string displayTitleFromPath(const std::string& path) {
  const std::size_t slash = path.find_last_of("/\\");
  std::string title = slash == std::string::npos ? path : path.substr(slash + 1);
  const std::size_t dot = title.find_last_of('.');
  if (dot != std::string::npos && dot > 0) title.resize(dot);
  for (char& ch : title) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 32 || c >= 127) ch = ' ';
  }
  if (title.empty()) title = "UNTITLED";
  return title;
}

struct CustomFile {
  FILE* file = nullptr;
  const std::atomic<std::uint32_t>* cancel = nullptr;
};

int customFileRead(void* opaque, std::uint8_t* buffer, int bufferSize) {
  auto* source = static_cast<CustomFile*>(opaque);
  if (source == nullptr || source->file == nullptr) return AVERROR(EIO);
  if (isCancelled(source->cancel)) return AVERROR_EXIT;

  const std::size_t count = std::fread(buffer, 1, static_cast<std::size_t>(bufferSize), source->file);
  if (count != 0) return static_cast<int>(count);
  if (std::ferror(source->file)) return AVERROR(errno != 0 ? errno : EIO);
  return AVERROR_EOF;
}

std::int64_t customFileSeek(void* opaque, std::int64_t offset, int whence) {
  auto* source = static_cast<CustomFile*>(opaque);
  if (source == nullptr || source->file == nullptr) return AVERROR(EIO);
  if (whence == AVSEEK_SIZE) {
    const long current = std::ftell(source->file);
    if (current < 0) return AVERROR(errno != 0 ? errno : EIO);
    if (std::fseek(source->file, 0, SEEK_END) != 0) return AVERROR(errno != 0 ? errno : EIO);
    const long end = std::ftell(source->file);
    if (std::fseek(source->file, current, SEEK_SET) != 0) return AVERROR(errno != 0 ? errno : EIO);
    return end < 0 ? AVERROR(errno != 0 ? errno : EIO) : static_cast<std::int64_t>(end);
  }

  whence &= ~AVSEEK_FORCE;
  if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) return AVERROR(EINVAL);
  if (std::fseek(source->file, static_cast<long>(offset), whence) != 0) {
    return AVERROR(errno != 0 ? errno : EIO);
  }
  const long position = std::ftell(source->file);
  return position < 0 ? AVERROR(errno != 0 ? errno : EIO) : static_cast<std::int64_t>(position);
}

struct FileAvio {
  CustomFile source;
  AVIOContext* context = nullptr;

  bool open(const std::string& path, const std::atomic<std::uint32_t>* cancel) {
    source.file = std::fopen(path.c_str(), "rb");
    if (source.file == nullptr) return false;
    source.cancel = cancel;

    auto* buffer = static_cast<std::uint8_t*>(av_malloc(kAvioBufferSize));
    if (buffer == nullptr) {
      std::fclose(source.file);
      source.file = nullptr;
      return false;
    }

    context = avio_alloc_context(buffer, kAvioBufferSize, 0, &source, &customFileRead, nullptr,
                                 &customFileSeek);
    if (context == nullptr) {
      av_free(buffer);
      std::fclose(source.file);
      source.file = nullptr;
      return false;
    }
    return true;
  }

  ~FileAvio() {
    if (context != nullptr) {
      av_freep(&context->buffer);
      avio_context_free(&context);
    }
    if (source.file != nullptr) std::fclose(source.file);
  }
};

struct FormatHandle {
  AVFormatContext* value = nullptr;
  bool opened = false;
  ~FormatHandle() {
    if (value == nullptr) return;
    if (opened) avformat_close_input(&value);
    else avformat_free_context(value);
  }
};

struct CodecHandle {
  AVCodecContext* value = nullptr;
  ~CodecHandle() { avcodec_free_context(&value); }
};

struct SwrHandle {
  SwrContext* value = nullptr;
  ~SwrHandle() { swr_free(&value); }
};

struct PacketHandle {
  AVPacket* value = av_packet_alloc();
  ~PacketHandle() { av_packet_free(&value); }
};

struct FrameHandle {
  AVFrame* value = av_frame_alloc();
  ~FrameHandle() { av_frame_free(&value); }
};

struct ChannelLayoutHandle {
  AVChannelLayout value{};
  ~ChannelLayoutHandle() { av_channel_layout_uninit(&value); }
};

}  // namespace

StreamDecodeResult decodeFileToPcmStream(const std::string& path,
                                         PcmStreamBuffer<>& output,
                                         const std::atomic<std::uint32_t>* cancel,
                                         std::atomic<std::uint32_t>* durationMilliseconds,
                                         std::uint64_t startFrame) {
  StreamDecodeResult result;
  result.title = displayTitleFromPath(path);

  // Every exit publishes completion after all successful frames have entered
  // the SPSC ring. The consumer may drain those frames before seeing EOF.
  struct FinishOnExit {
    PcmStreamBuffer<>& stream;
    ~FinishOnExit() { stream.finish(); }
  } finishOnExit{output};

  if (isCancelled(cancel)) {
    result.cancelled = true;
    result.error = "cancelled";
    return result;
  }

  FileAvio io;
  if (!io.open(path, cancel)) {
    result.cancelled = isCancelled(cancel);
    result.error = result.cancelled ? "cancelled" : "open failed: cannot open file";
    return result;
  }

  FormatHandle format;
  format.value = avformat_alloc_context();
  if (format.value == nullptr) {
    result.error = "open failed: format allocation failed";
    return result;
  }
  format.value->pb = io.context;
  format.value->flags |= AVFMT_FLAG_CUSTOM_IO;

  int error = avformat_open_input(&format.value, path.c_str(), nullptr, nullptr);
  if (error < 0) {
    result.cancelled = isCancelled(cancel) || error == AVERROR_EXIT;
    result.error = result.cancelled ? "cancelled" : "open failed: " + avError(error);
    return result;
  }
  format.opened = true;

  error = avformat_find_stream_info(format.value, nullptr);
  if (error < 0) {
    result.cancelled = isCancelled(cancel) || error == AVERROR_EXIT;
    result.error = result.cancelled ? "cancelled" : "no stream info: " + avError(error);
    return result;
  }

  const int streamIndex = av_find_best_stream(format.value, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (streamIndex < 0) {
    result.error = "no audio stream";
    return result;
  }

  AVStream* audioStream = format.value->streams[streamIndex];
  const AVCodec* decoder = avcodec_find_decoder(audioStream->codecpar->codec_id);
  if (decoder == nullptr) {
    result.error = "unsupported audio codec";
    return result;
  }

  CodecHandle codec;
  codec.value = avcodec_alloc_context3(decoder);
  if (codec.value == nullptr) {
    result.error = "decoder allocation failed";
    return result;
  }

  error = avcodec_parameters_to_context(codec.value, audioStream->codecpar);
  if (error >= 0) error = avcodec_open2(codec.value, decoder, nullptr);
  if (error < 0) {
    result.error = "decoder open failed: " + avError(error);
    return result;
  }
  if (codec.value->sample_rate <= 0) {
    result.error = "invalid source sample rate";
    return result;
  }
  if (codec.value->ch_layout.nb_channels <= 0) {
    av_channel_layout_default(&codec.value->ch_layout, 2);
  }

  ChannelLayoutHandle outputLayout;
  av_channel_layout_default(&outputLayout.value, 2);

  SwrHandle resampler;
  error = swr_alloc_set_opts2(&resampler.value, &outputLayout.value, AV_SAMPLE_FMT_S16,
                              kOutputSampleRate, &codec.value->ch_layout,
                              codec.value->sample_fmt, codec.value->sample_rate, 0, nullptr);
  if (error < 0 || resampler.value == nullptr) {
    result.error = "resampler allocation failed";
    return result;
  }
  error = swr_init(resampler.value);
  if (error < 0) {
    result.error = "resampler init failed: " + avError(error);
    return result;
  }

  PacketHandle packet;
  FrameHandle frame;
  if (packet.value == nullptr || frame.value == nullptr) {
    result.error = "decoder packet/frame allocation failed";
    return result;
  }

  const double streamDuration =
      audioStream->duration != AV_NOPTS_VALUE
          ? static_cast<double>(audioStream->duration) * av_q2d(audioStream->time_base)
          : 0.0;
  const double formatDuration = format.value->duration != AV_NOPTS_VALUE
                                    ? static_cast<double>(format.value->duration) / AV_TIME_BASE
                                    : 0.0;
  result.durationSeconds = streamDuration > 0.0 ? streamDuration : formatDuration;
  if (durationMilliseconds != nullptr && result.durationSeconds > 0.0) {
    const double milliseconds = std::min<double>(result.durationSeconds * 1000.0, 4294967294.0);
    durationMilliseconds->store(static_cast<std::uint32_t>(milliseconds), std::memory_order_release);
  }

  std::vector<PcmFrame> converted;
  std::string decodeError;
  bool stopped = false;
  std::uint64_t decodedOutputFrames = 0;

  // Trim in normalized 48 kHz output frames. This is sample-exact for every
  // codec and avoids timestamp/preroll ambiguity; indexed seeking can optimize
  // the scan later without changing the public frame-offset contract.
  auto publishFrames = [&](const PcmFrame* frames, std::size_t count) -> bool {
    const std::uint64_t remainingToSkip =
        decodedOutputFrames < startFrame ? startFrame - decodedOutputFrames : 0;
    const std::size_t skip = static_cast<std::size_t>(
        std::min<std::uint64_t>(remainingToSkip, static_cast<std::uint64_t>(count)));
    decodedOutputFrames += count;
    if (skip == count) return true;

    frames += skip;
    count -= skip;
    std::size_t offset = 0;
    while (offset < count) {
      if (isCancelled(cancel)) {
        result.cancelled = true;
        return false;
      }
      const std::size_t written = output.write(frames + offset, count - offset);
      offset += written;
      if (written == 0) SDL_Delay(1);  // Back-pressure is worker-only.
    }
    result.framesDecoded += count;
    return true;
  };

  auto convertCurrentFrame = [&]() -> bool {
    const std::int64_t delayed = swr_get_delay(resampler.value, codec.value->sample_rate);
    const std::int64_t capacity64 =
        av_rescale_rnd(delayed + frame.value->nb_samples, kOutputSampleRate,
                       codec.value->sample_rate, AV_ROUND_UP) + 256;
    if (capacity64 <= 0 || capacity64 > INT_MAX) {
      decodeError = "decoded frame is too large";
      return false;
    }

    converted.resize(static_cast<std::size_t>(capacity64));
    std::uint8_t* outputPlanes[1] = {reinterpret_cast<std::uint8_t*>(converted.data())};
    const int produced = swr_convert(resampler.value, outputPlanes, static_cast<int>(capacity64),
                                     const_cast<const std::uint8_t**>(frame.value->extended_data),
                                     frame.value->nb_samples);
    if (produced < 0) {
      decodeError = "resample failed: " + avError(produced);
      return false;
    }
    return produced == 0 || publishFrames(converted.data(), static_cast<std::size_t>(produced));
  };

  auto receiveAvailableFrames = [&]() -> bool {
    for (;;) {
      const int received = avcodec_receive_frame(codec.value, frame.value);
      if (received == AVERROR(EAGAIN) || received == AVERROR_EOF) return true;
      if (received < 0) {
        decodeError = "decode failed: " + avError(received);
        return false;
      }
      const bool convertedOk = convertCurrentFrame();
      av_frame_unref(frame.value);
      if (!convertedOk) return false;
    }
  };

  while (!stopped && !isCancelled(cancel)) {
    error = av_read_frame(format.value, packet.value);
    if (error == AVERROR_EOF) break;
    if (error < 0) {
      if (error == AVERROR_EXIT || isCancelled(cancel)) result.cancelled = true;
      else decodeError = "read failed: " + avError(error);
      break;
    }

    if (packet.value->stream_index == streamIndex) {
      error = avcodec_send_packet(codec.value, packet.value);
      if (error == AVERROR(EAGAIN)) {
        if (!receiveAvailableFrames()) stopped = true;
        if (!stopped) error = avcodec_send_packet(codec.value, packet.value);
      }
      if (!stopped && error < 0) {
        decodeError = "packet submit failed: " + avError(error);
        stopped = true;
      }
      if (!stopped && !receiveAvailableFrames()) stopped = true;
    }
    av_packet_unref(packet.value);
  }

  if (isCancelled(cancel)) result.cancelled = true;

  if (!stopped && !result.cancelled && decodeError.empty()) {
    error = avcodec_send_packet(codec.value, nullptr);
    if (error == AVERROR(EAGAIN)) {
      if (!receiveAvailableFrames()) stopped = true;
      if (!stopped) error = avcodec_send_packet(codec.value, nullptr);
    }
    if (!stopped && error < 0 && error != AVERROR_EOF) {
      decodeError = "decoder flush failed: " + avError(error);
      stopped = true;
    }
    if (!stopped && !receiveAvailableFrames()) stopped = true;
  }

  // Drain the resampler after the codec has reached EOF.
  if (!stopped && !result.cancelled && decodeError.empty()) {
    for (;;) {
      if (isCancelled(cancel)) {
        result.cancelled = true;
        break;
      }
      const std::int64_t delay = swr_get_delay(resampler.value, codec.value->sample_rate);
      if (delay <= 0) break;
      const std::int64_t capacity64 =
          av_rescale_rnd(delay, kOutputSampleRate, codec.value->sample_rate, AV_ROUND_UP) + 32;
      if (capacity64 <= 0 || capacity64 > INT_MAX) {
        decodeError = "resampler flush buffer is too large";
        break;
      }
      converted.resize(static_cast<std::size_t>(capacity64));
      std::uint8_t* outputPlanes[1] = {reinterpret_cast<std::uint8_t*>(converted.data())};
      const int produced = swr_convert(resampler.value, outputPlanes, static_cast<int>(capacity64),
                                       nullptr, 0);
      if (produced < 0) {
        decodeError = "resampler flush failed: " + avError(produced);
        break;
      }
      if (produced == 0) break;
      if (!publishFrames(converted.data(), static_cast<std::size_t>(produced))) break;
    }
  }

  if (result.cancelled) {
    result.error = "cancelled";
  } else if (!decodeError.empty()) {
    result.error = decodeError;
  } else if (result.framesDecoded == 0) {
    result.error = "no audio decoded";
  } else {
    result.ok = true;
  }

  if (result.durationSeconds <= 0.0 && decodedOutputFrames > 0) {
    // Include the worker-discarded prefix when estimating total duration.
    result.durationSeconds = static_cast<double>(decodedOutputFrames) / kOutputSampleRate;
  }
  if (durationMilliseconds != nullptr && durationMilliseconds->load(std::memory_order_acquire) == 0 &&
      result.durationSeconds > 0.0) {
    const double milliseconds = std::min<double>(result.durationSeconds * 1000.0, 4294967294.0);
    durationMilliseconds->store(static_cast<std::uint32_t>(milliseconds), std::memory_order_release);
  }
  return result;
}

}  // namespace nx
