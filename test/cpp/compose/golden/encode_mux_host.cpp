// Host-test muxer for the G4 encode tests (FFmpeg's mp4 / webm muxers), kept
// out of the Objective-C++ test: AVFoundation's AVMediaType clashes with
// FFmpeg's.
#include "encode_mux_host.h"

#include <cstring>

extern "C" {
#include <libavformat/avformat.h>
}

namespace sherpa_onnx {
namespace video {

Status MuxForTest(const std::string& path, const std::string& codec, int w, int h, const ColorDescription& color,
           const std::vector<uint8_t>& config, const std::vector<EncodedPacket>& pkts) {
  AVFormatContext* fmt = nullptr;
  const bool webm = codec == "vp9";
  if (avformat_alloc_output_context2(&fmt, nullptr, webm ? "webm" : "mp4", path.c_str()) < 0) {
    return Status::Fail(kErrEncodeFailed, "muxer");
  }
  AVStream* vs = avformat_new_stream(fmt, nullptr);
  vs->time_base = AVRational{1, 1000000};
  vs->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
  vs->codecpar->codec_id = webm ? AV_CODEC_ID_VP9 : codec == "hevc" ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
  vs->codecpar->width = w;
  vs->codecpar->height = h;
  vs->codecpar->color_primaries = static_cast<AVColorPrimaries>(color.primaries);
  vs->codecpar->color_trc = static_cast<AVColorTransferCharacteristic>(color.transfer);
  vs->codecpar->color_space = static_cast<AVColorSpace>(color.matrix);
  vs->codecpar->color_range = static_cast<AVColorRange>(color.range);
  if (codec == "hevc") vs->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
  if (!config.empty() && !webm) {
    vs->codecpar->extradata =
        static_cast<uint8_t*>(av_mallocz(config.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    memcpy(vs->codecpar->extradata, config.data(), config.size());
    vs->codecpar->extradata_size = static_cast<int>(config.size());
  }
  AVDictionary* opts = nullptr;
  if (!webm) av_dict_set(&opts, "movflags", "+write_colr", 0);
  if (avio_open(&fmt->pb, path.c_str(), AVIO_FLAG_WRITE) < 0 || avformat_write_header(fmt, &opts) < 0) {
    av_dict_free(&opts);
    avformat_free_context(fmt);
    return Status::Fail(kErrEncodeFailed, "write header");
  }
  av_dict_free(&opts);
  for (const auto& p : pkts) {
    AVPacket* pk = av_packet_alloc();
    av_new_packet(pk, static_cast<int>(p.payload.size()));
    memcpy(pk->data, p.payload.data(), p.payload.size());
    pk->pts = av_rescale_q(p.ptsUs, AVRational{1, 1000000}, vs->time_base);
    pk->dts = av_rescale_q(p.dtsUs != 0 ? p.dtsUs : p.ptsUs, AVRational{1, 1000000}, vs->time_base);
    pk->duration = av_rescale_q(33333, AVRational{1, 1000000}, vs->time_base);
    pk->flags = (p.flags & kSampleKey) ? AV_PKT_FLAG_KEY : 0;
    pk->stream_index = vs->index;
    av_interleaved_write_frame(fmt, pk);
    av_packet_free(&pk);
  }
  av_write_trailer(fmt);
  avio_closep(&fmt->pb);
  avformat_free_context(fmt);
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx
