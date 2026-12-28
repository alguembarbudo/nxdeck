#include "track.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "mixer_dsp.h"
#include "util.h"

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

// Limits chosen to keep memory bounded on Switch. 48 kHz stereo S16 is
// 192 KB/s, so 20 minutes is roughly 230 MB of PCM.
constexpr int kMaxFrames = 20 * 60 * kSampleRate;
constexpr int kPeakBuckets = 1024;
constexpr float kLowShelfHz = 140.0f;

std::string avError(int err) {
  char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
  av_strerror(err, buf, sizeof(buf));
  return std::string(buf);
}

// Estimates tempo with a simple energy-onset autocorrelation. This is not a
// full beat tracker: it works well for steady beats and can be corrected with
// the HALF/DOUBLE BPM buttons in the UI.
double estimateBpm(const std::vector<int16_t>& samples, const std::vector<int16_t>& lowSamples) {
  constexpr int kHop = 512;
  const int frames = static_cast<int>(samples.size() / 2);
  const int lowFrames = static_cast<int>(lowSamples.size() / 2);
  const int n = std::min(frames / kHop, static_cast<int>(180.0 * kSampleRate / kHop));
  if (n < 400) return 0.0;

  std::vector<float> env(n, 0.0f);
  for (int i = 0; i < n; ++i) {
    double sum = 0.0;
    const int base = i * kHop;
    for (int j = 0; j < kHop; ++j) {
      double m = 0.0;
      const int f = base + j;
      m += samples[2 * f] * (1.0 / 32768.0);
      m += samples[2 * f + 1] * (1.0 / 32768.0);
      if (f < lowFrames) {
        double l = 0.0;
        l += lowSamples[2 * f] * (1.0 / 32768.0);
        l += lowSamples[2 * f + 1] * (1.0 / 32768.0);
        m += 1.5 * l;
      }
      sum += m * m;
    }
    env[i] = static_cast<float>(std::sqrt(sum / kHop));
  }

  // Onset strength: positive energy difference, then remove slow trend.
  std::vector<float> onset(n, 0.0f);
  float mean = 0.0f;
  for (int i = 1; i < n; ++i) {
    float d = env[i] - env[i - 1];
    onset[i] = d > 0.0f ? d : 0.0f;
    mean += onset[i];
  }
  mean /= static_cast<float>(n);
  for (int i = 0; i < n; ++i) onset[i] = std::max(0.0f, onset[i] - 0.5f * mean);

  // Lags for 70..180 BPM: bpm = 60 * (48000 / kHop) / lag = 5625 / lag.
  const int minLag = 5625 / 180;  // 31
  const int maxLag = 5625 / 70;   // 80
  double bestScore = -1.0;
  int bestLag = 0;
  std::vector<double> scores(maxLag + 1, 0.0);
  for (int lag = minLag; lag <= maxLag; ++lag) {
    double r = 0.0;
    for (int i = 0; i + lag < n; ++i) r += onset[i] * onset[i + lag];
    r /= static_cast<double>(n - lag);
    const double bpm = 5625.0 / lag;
    // Mild preference for musically central tempos, which helps choose
    // between half and double time peaks of the autocorrelation.
    const double oct = std::log(bpm / 122.0) / std::log(2.0);
    const double prior = 1.0 + 0.22 * std::exp(-0.5 * (oct / 0.55) * (oct / 0.55));
    scores[lag] = r * prior;
    if (scores[lag] > bestScore) {
      bestScore = scores[lag];
      bestLag = lag;
    }
  }
  if (bestLag == 0) return 0.0;

  double refined = static_cast<double>(bestLag);
  if (bestLag > minLag && bestLag < maxLag) {
    const double a = scores[bestLag - 1];
    const double b = scores[bestLag];
    const double c = scores[bestLag + 1];
    const double denom = (a - 2.0 * b + c);
    if (std::fabs(denom) > 1e-12) {
      double delta = 0.5 * (a - c) / denom;
      delta = clampd(delta, -0.5, 0.5);
      refined += delta;
    }
  }
  double bpm = 5625.0 / refined;
  if (bpm < 60.0) bpm *= 2.0;
  if (bpm > 200.0) bpm *= 0.5;
  return bpm;
}

// The FFmpeg build shipped with devkitPro for Switch has no protocols (no
// "file:"), so avformat_open_input(path) fails with "Protocol not found".
// Read the file ourselves with stdio and hand FFmpeg a custom AVIOContext.
constexpr int kAvioBufferSize = 32 * 1024;

struct CustomFile {
  FILE* f = nullptr;
  const std::atomic<bool>* cancel = nullptr;
};

int customFileRead(void* opaque, uint8_t* buf, int bufSize) {
  auto* cf = static_cast<CustomFile*>(opaque);
  if (!cf || !cf->f) return AVERROR(EIO);
  if (cf->cancel && cf->cancel->load()) return AVERROR_EXIT;
  const size_t n = std::fread(buf, 1, static_cast<size_t>(bufSize), cf->f);
  if (n > 0) return static_cast<int>(n);
  if (std::ferror(cf->f)) return AVERROR(errno ? errno : EIO);
  return AVERROR_EOF;
}

int64_t customFileSeek(void* opaque, int64_t offset, int whence) {
  auto* cf = static_cast<CustomFile*>(opaque);
  if (!cf || !cf->f) return AVERROR(EIO);
  if (whence == AVSEEK_SIZE) {
    const long cur = std::ftell(cf->f);
    if (cur < 0) return AVERROR(errno ? errno : EIO);
    if (std::fseek(cf->f, 0, SEEK_END) != 0) return AVERROR(errno ? errno : EIO);
    const long end = std::ftell(cf->f);
    if (std::fseek(cf->f, cur, SEEK_SET) != 0) return AVERROR(errno ? errno : EIO);
    return end < 0 ? AVERROR(errno ? errno : EIO) : static_cast<int64_t>(end);
  }
  whence &= ~AVSEEK_FORCE;
  if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) return AVERROR(EINVAL);
  if (std::fseek(cf->f, static_cast<long>(offset), whence) != 0) return AVERROR(errno ? errno : EIO);
  const long pos = std::ftell(cf->f);
  return pos < 0 ? AVERROR(errno ? errno : EIO) : static_cast<int64_t>(pos);
}

struct FileAvio {
  CustomFile file;
  AVIOContext* avio = nullptr;

  bool open(const std::string& path, const std::atomic<bool>* cancel) {
    file.f = std::fopen(path.c_str(), "rb");
    if (!file.f) return false;
    file.cancel = cancel;
    auto* buffer = static_cast<uint8_t*>(av_malloc(kAvioBufferSize));
    if (!buffer) {
      std::fclose(file.f);
      file.f = nullptr;
      return false;
    }
    avio = avio_alloc_context(buffer, kAvioBufferSize, 0, &file, &customFileRead, nullptr, &customFileSeek);
    if (!avio) {
      av_free(buffer);
      std::fclose(file.f);
      file.f = nullptr;
      return false;
    }
    return true;
  }

  ~FileAvio() {
    if (avio) {
      av_freep(&avio->buffer);
      avio_context_free(&avio);
    }
    if (file.f) std::fclose(file.f);
  }
};

}  // namespace

LoadResult loadTrackPcm(const std::string& path, const std::atomic<bool>* cancel) {
  LoadResult result;
  auto track = std::make_shared<TrackPcm>();
  track->path = path;
  track->title = sanitizeForDisplay(fileStem(path));
  if (track->title.empty()) track->title = "UNTITLED";

  FileAvio io;
  if (!io.open(path, cancel)) {
    result.error = "open failed: cannot open file";
    return result;
  }
  AVFormatContext* fmt = avformat_alloc_context();
  if (!fmt) {
    result.error = "open failed: format alloc failed";
    return result;
  }
  fmt->pb = io.avio;
  fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
  int err = avformat_open_input(&fmt, path.c_str(), nullptr, nullptr);
  if (err < 0) {
    result.error = "open failed: " + avError(err);
    return result;
  }
  err = avformat_find_stream_info(fmt, nullptr);
  if (err < 0) {
    avformat_close_input(&fmt);
    result.error = "no stream info: " + avError(err);
    return result;
  }
  const int streamIndex = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (streamIndex < 0) {
    avformat_close_input(&fmt);
    result.error = "no audio stream";
    return result;
  }
  AVStream* stream = fmt->streams[streamIndex];
  const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
  if (!codec) {
    avformat_close_input(&fmt);
    result.error = "unsupported codec";
    return result;
  }
  AVCodecContext* ctx = avcodec_alloc_context3(codec);
  if (!ctx) {
    avformat_close_input(&fmt);
    result.error = "decoder alloc failed";
    return result;
  }
  err = avcodec_parameters_to_context(ctx, stream->codecpar);
  if (err >= 0) err = avcodec_open2(ctx, codec, nullptr);
  if (err < 0) {
    result.error = "decoder open failed: " + avError(err);
    avcodec_free_context(&ctx);
    avformat_close_input(&fmt);
    return result;
  }
  if (ctx->ch_layout.nb_channels <= 0) av_channel_layout_default(&ctx->ch_layout, 2);

  AVChannelLayout outLayout;
  av_channel_layout_default(&outLayout, 2);

  SwrContext* swr = nullptr;
  err = swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_S16, kSampleRate,
                            &ctx->ch_layout, ctx->sample_fmt, ctx->sample_rate, 0, nullptr);
  if (err < 0 || !swr) {
    result.error = "resampler alloc failed";
    swr_free(&swr);
    avcodec_free_context(&ctx);
    avformat_close_input(&fmt);
    return result;
  }
  err = swr_init(swr);
  if (err < 0) {
    result.error = "resampler init failed: " + avError(err);
    swr_free(&swr);
    avcodec_free_context(&ctx);
    avformat_close_input(&fmt);
    return result;
  }

  AVPacket* pkt = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  std::vector<int16_t> tmp;
  std::vector<int16_t> converted;

  // Estimate capacity from container duration when available.
  const double estimatedDuration =
      (stream->duration != AV_NOPTS_VALUE) ? static_cast<double>(stream->duration) * av_q2d(stream->time_base)
                                           : 0.0;
  const double fmtDuration = (fmt->duration != AV_NOPTS_VALUE) ? static_cast<double>(fmt->duration) / AV_TIME_BASE : 0.0;
  const double durGuess = estimatedDuration > 0.0 ? estimatedDuration : fmtDuration;
  if (durGuess > 0.0 && durGuess < 3600.0) {
    converted.reserve(static_cast<size_t>(std::min<double>(durGuess * kSampleRate, kMaxFrames)) * 2);
  }

  bool cancelled = false;
  bool truncated = false;
  int totalFrames = 0;

  auto drainFrame = [&]() {
    const int outCap = static_cast<int>(
        av_rescale_rnd(swr_get_delay(swr, ctx->sample_rate) + frame->nb_samples, kSampleRate,
                       ctx->sample_rate, AV_ROUND_UP)) + 256;
    tmp.resize(static_cast<size_t>(outCap) * 2);
    uint8_t* outPtrs[1] = {reinterpret_cast<uint8_t*>(tmp.data())};
    const int got = swr_convert(swr, outPtrs, outCap,
                                const_cast<const uint8_t**>(frame->extended_data), frame->nb_samples);
    if (got > 0) {
      const int remain = kMaxFrames - totalFrames;
      const int take = std::min(got, remain);
      if (take > 0) {
        converted.insert(converted.end(), tmp.data(), tmp.data() + static_cast<size_t>(take) * 2);
        totalFrames += take;
      }
      if (got > remain) truncated = true;
    }
  };

  while (!cancelled) {
    if (cancel && cancel->load()) {
      cancelled = true;
      break;
    }
    err = av_read_frame(fmt, pkt);
    if (err == AVERROR_EOF) break;
    if (err < 0) {
      logMsg("decode: read error on %s: %s", track->title.c_str(), avError(err).c_str());
      break;
    }
    if (pkt->stream_index == streamIndex) {
      err = avcodec_send_packet(ctx, pkt);
      if (err >= 0) {
        while (avcodec_receive_frame(ctx, frame) == 0) {
          drainFrame();
          av_frame_unref(frame);
          if (totalFrames >= kMaxFrames) {
            truncated = true;
            break;
          }
        }
      }
    }
    av_packet_unref(pkt);
    if (truncated) break;
  }

  // Flush decoder and resampler.
  if (!cancelled && !truncated) {
    avcodec_send_packet(ctx, nullptr);
    while (avcodec_receive_frame(ctx, frame) == 0) {
      drainFrame();
      av_frame_unref(frame);
      if (totalFrames >= kMaxFrames) break;
    }
    for (;;) {
      tmp.assign(4096 * 2, 0);
      uint8_t* outPtrs[1] = {reinterpret_cast<uint8_t*>(tmp.data())};
      const int got = swr_convert(swr, outPtrs, 4096, nullptr, 0);
      if (got <= 0) break;
      const int remain = kMaxFrames - totalFrames;
      const int take = std::min(got, remain);
      if (take > 0) {
        converted.insert(converted.end(), tmp.data(), tmp.data() + static_cast<size_t>(take) * 2);
        totalFrames += take;
      }
      if (got > remain || totalFrames >= kMaxFrames) break;
    }
  }

  av_frame_free(&frame);
  av_packet_free(&pkt);
  swr_free(&swr);
  av_channel_layout_uninit(&outLayout);
  avcodec_free_context(&ctx);
  avformat_close_input(&fmt);

  if (cancelled) {
    result.error = "cancelled";
    return result;
  }
  if (converted.size() < 2 * 16) {
    result.error = "no audio decoded";
    return result;
  }

  track->samples = std::move(converted);
  const int frames = track->frames();
  track->duration = static_cast<double>(frames) / kSampleRate;

  // Waveform overview (full-band RMS + low-passed RMS) and a low-passed copy
  // of a short window used by the BPM estimator to emphasize kick drums.
  track->peaks.resize(kPeakBuckets);
  track->lowPeaks.resize(kPeakBuckets);
  {
    // One-pole low-pass at ~140 Hz running over the whole track.
    const float a = 1.0f - std::exp(-2.0f * kPi * kLowShelfHz / kSampleRate);
    float lpL = 0.0f, lpR = 0.0f;
    const int bucketFrames = std::max(1, frames / kPeakBuckets);
    double sumAll = 0.0, sumLow = 0.0;
    int inBucket = 0;
    int bucket = 0;
    const int bpmFrames = std::min(frames, 180 * kSampleRate);
    std::vector<int16_t> lowSamples(static_cast<size_t>(bpmFrames) * 2, 0);

    for (int f = 0; f < frames; ++f) {
      if ((f & 0x3FFF) == 0 && cancel && cancel->load()) {
        result.error = "cancelled";
        return result;
      }
      const float l = track->samples[2 * f] * (1.0f / 32768.0f);
      const float r = track->samples[2 * f + 1] * (1.0f / 32768.0f);
      lpL += a * (l - lpL);
      lpR += a * (r - lpR);
      if (f < bpmFrames) {
        lowSamples[2 * f] = static_cast<int16_t>(clampf(lpL, -1.0f, 1.0f) * 32767.0f);
        lowSamples[2 * f + 1] = static_cast<int16_t>(clampf(lpR, -1.0f, 1.0f) * 32767.0f);
      }
      sumAll += static_cast<double>(l) * l + static_cast<double>(r) * r;
      sumLow += static_cast<double>(lpL) * lpL + static_cast<double>(lpR) * lpR;
      if (++inBucket >= bucketFrames && bucket < kPeakBuckets) {
        const float rmsAll = static_cast<float>(std::sqrt(sumAll / (2.0 * inBucket)));
        const float rmsLow = static_cast<float>(std::sqrt(sumLow / (2.0 * inBucket)));
        track->peaks[bucket] = clampf(std::sqrt(rmsAll * 2.4f), 0.0f, 1.0f);
        track->lowPeaks[bucket] = clampf(std::sqrt(rmsLow * 4.0f), 0.0f, 1.0f);
        sumAll = sumLow = 0.0;
        inBucket = 0;
        ++bucket;
      }
    }
    while (bucket < kPeakBuckets) {
      track->peaks[bucket] = 0.0f;
      track->lowPeaks[bucket] = 0.0f;
      ++bucket;
    }
    if (cancel && cancel->load()) {
      result.error = "cancelled";
      return result;
    }
    track->bpm = estimateBpm(track->samples, lowSamples);
  }

  track->valid = true;
  logMsg("loaded '%s': %d frames (%.1f s), bpm %.1f%s", track->title.c_str(), frames, track->duration,
         track->bpm, truncated ? " [truncated to 20 min]" : "");

  result.track = track;
  return result;
}

}  // namespace nx
