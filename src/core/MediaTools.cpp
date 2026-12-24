#include "MediaTools.h"

#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace pc {
namespace fs = std::filesystem;
namespace {

struct InputDeleter { void operator()(AVFormatContext* c) const { avformat_close_input(&c); } };
struct CodecDeleter { void operator()(AVCodecContext* c) const { avcodec_free_context(&c); } };
struct FrameFree { void operator()(AVFrame* f) const { av_frame_free(&f); } };
struct PacketFree { void operator()(AVPacket* p) const { av_packet_free(&p); } };
using Input = std::unique_ptr<AVFormatContext, InputDeleter>;
using Codec = std::unique_ptr<AVCodecContext, CodecDeleter>;
using Frame = std::unique_ptr<AVFrame, FrameFree>;
using Packet = std::unique_ptr<AVPacket, PacketFree>;

Input openInput(const fs::path& file) {
    AVFormatContext* raw = nullptr;
    checkAv(avformat_open_input(&raw, pathUtf8(file).c_str(), nullptr, nullptr), "The file could not be opened");
    Input input(raw);
    checkAv(avformat_find_stream_info(raw, nullptr), "The file could not be read");
    return input;
}

int videoStream(AVFormatContext* input) {
    return checkAv(av_find_best_stream(input, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0), "The file has no video");
}

Codec openDecoder(const AVStream* stream) {
    const AVCodec* codec = nullptr;
    // The built-in AV1 decoder only drives hardware; dav1d decodes everywhere.
    if (stream->codecpar->codec_id == AV_CODEC_ID_AV1) codec = avcodec_find_decoder_by_name("libdav1d");
    if (!codec) codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) throw Error("No decoder for this video");
    Codec ctx(avcodec_alloc_context3(codec));
    checkAv(avcodec_parameters_to_context(ctx.get(), stream->codecpar), "Decoder");
    ctx->thread_count = 2;
    checkAv(avcodec_open2(ctx.get(), codec, nullptr), "Decoder");
    return ctx;
}

// Decodes the first picture available from the current read position; null at the end of the file.
Frame decodeNext(AVFormatContext* input, int stream, AVCodecContext* decoder) {
    Packet packet(av_packet_alloc());
    Frame frame(av_frame_alloc());
    while (av_read_frame(input, packet.get()) >= 0) {
        if (packet->stream_index == stream) {
            const int err = avcodec_send_packet(decoder, packet.get());
            if (err < 0 && err != AVERROR(EAGAIN)) checkAv(err, "Decoding");
            const int got = avcodec_receive_frame(decoder, frame.get());
            if (got >= 0) return frame;
            if (got != AVERROR(EAGAIN)) checkAv(got, "Decoding");
        }
        av_packet_unref(packet.get());
    }
    avcodec_send_packet(decoder, nullptr);
    return avcodec_receive_frame(decoder, frame.get()) >= 0 ? std::move(frame) : nullptr;
}

void seekTo(AVFormatContext* input, AVCodecContext* decoder, double seconds) {
    avcodec_flush_buffers(decoder);
    av_seek_frame(input, -1, int64_t(seconds * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
}

MediaInfo describe(AVFormatContext* input, const fs::path& file) {
    MediaInfo info;
    std::error_code ec;
    info.fileBytes = fs::file_size(file, ec);
    if (input->duration > 0) info.duration = double(input->duration) / AV_TIME_BASE;
    for (unsigned i = 0; i < input->nb_streams; ++i) {
        const AVStream* s = input->streams[i];
        if (s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && info.size.empty()) {
            info.size = {s->codecpar->width, s->codecpar->height};
            const AVRational rate = s->avg_frame_rate.num ? s->avg_frame_rate : s->r_frame_rate;
            info.fps = rate.den ? av_q2d(rate) : 0;
            info.videoCodec = avcodec_get_name(s->codecpar->codec_id);
            if (const char* f = av_get_pix_fmt_name(AVPixelFormat(s->codecpar->format))) info.pixelFormat = f;
        } else if (s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            info.audioTracks.push_back(avcodec_get_name(s->codecpar->codec_id));
        }
    }
    return info;
}

}  // namespace

MediaInfo probeMedia(const fs::path& file) {
    const auto input = openInput(file);
    return describe(input.get(), file);
}

VerifyResult verifyRecording(const fs::path& file) {
    VerifyResult r;
    try {
        const auto input = openInput(file);
        r.info = describe(input.get(), file);
        const int stream = videoStream(input.get());
        if (r.info.duration <= 0) throw Error("The file has no duration");
        const auto decoder = openDecoder(input->streams[stream]);
        if (!decodeNext(input.get(), stream, decoder.get())) throw Error("The first picture could not be decoded");
        seekTo(input.get(), decoder.get(), std::max(0.0, r.info.duration - 2.5));
        if (!decodeNext(input.get(), stream, decoder.get())) throw Error("The end of the file could not be decoded");
        r.ok = true;
    } catch (const std::exception& e) {
        r.problem = e.what();
    }
    return r;
}

void remux(const fs::path& input, const fs::path& output, const std::function<bool(double)>& progress) {
    const auto in = openInput(input);
    AVFormatContext* out = nullptr;
    checkAv(avformat_alloc_output_context2(&out, nullptr, nullptr, pathUtf8(output).c_str()), "Unknown file type");
    bool created = false;
    try {
        std::vector<int> map(in->nb_streams, -1);
        std::vector<AVRational> gridRate(in->nb_streams, AVRational{0, 1});
        const bool mov = std::string_view(out->oformat->name) == "mp4" || std::string_view(out->oformat->name) == "mov";
        for (unsigned i = 0; i < in->nb_streams; ++i) {
            const AVStream* src = in->streams[i];
            const auto type = src->codecpar->codec_type;
            if (type != AVMEDIA_TYPE_VIDEO && type != AVMEDIA_TYPE_AUDIO) continue;
            AVStream* dst = avformat_new_stream(out, nullptr);
            checkAv(avcodec_parameters_copy(dst->codecpar, src->codecpar), "Stream parameters");
            dst->codecpar->codec_tag = 0;
            if (mov && src->codecpar->codec_id == AV_CODEC_ID_HEVC) dst->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
            dst->time_base = src->time_base;
            dst->avg_frame_rate = src->avg_frame_rate;
            dst->r_frame_rate = src->r_frame_rate;
            dst->disposition = src->disposition;
            av_dict_copy(&dst->metadata, src->metadata, 0);
            // Matroska rounds times to 1 ms. Recordings sit on an exact frame grid, so the original
            // times can be restored for containers with a finer clock.
            if (mov && type == AVMEDIA_TYPE_VIDEO && src->r_frame_rate.num > 0) {
                gridRate[i] = src->r_frame_rate;
                dst->time_base = av_inv_q(src->r_frame_rate);
            }
            map[i] = dst->index;
        }
        checkAv(avio_open(&out->pb, pathUtf8(output).c_str(), AVIO_FLAG_WRITE), "The output file could not be created");
        created = true;
        checkAv(avformat_write_header(out, nullptr), "The streams do not fit this container");
        Packet packet(av_packet_alloc());
        Ticks lastReport = 0;
        int err = 0;
        while ((err = av_read_frame(in.get(), packet.get())) >= 0) {
            const int source = packet->stream_index;
            if (map[size_t(source)] < 0) {
                av_packet_unref(packet.get());
                continue;
            }
            const AVRational from = in->streams[source]->time_base;
            AVStream* dst = out->streams[map[size_t(source)]];
            if (progress && in->duration > 0 && packet->pts != AV_NOPTS_VALUE && nowTicks() - lastReport > 100 * kTicksPerMs) {
                lastReport = nowTicks();
                if (!progress(std::clamp(double(packet->pts) * av_q2d(from) * AV_TIME_BASE / double(in->duration), 0.0, 1.0)))
                    throw Error("Cancelled");
            }
            packet->stream_index = dst->index;
            if (gridRate[size_t(source)].num) {
                const AVRational frame = av_inv_q(gridRate[size_t(source)]);
                const auto snap = [&](int64_t t) {
                    if (t == AV_NOPTS_VALUE) return t;
                    const int64_t index = av_rescale_q_rnd(t, from, frame, AV_ROUND_NEAR_INF);
                    const int64_t back = av_rescale_q_rnd(index, frame, from, AV_ROUND_NEAR_INF);
                    return std::abs(back - t) <= 1 ? av_rescale_q(index, frame, dst->time_base) : av_rescale_q(t, from, dst->time_base);
                };
                packet->pts = snap(packet->pts);
                packet->dts = snap(packet->dts);
                packet->duration = av_rescale_q(1, frame, dst->time_base);
            } else {
                av_packet_rescale_ts(packet.get(), from, dst->time_base);
            }
            packet->pos = -1;
            checkAv(av_interleaved_write_frame(out, packet.get()), "Writing the converted file");
        }
        // A damaged tail is expected when repairing an interrupted recording.
        if (err != AVERROR_EOF) logWarn("Remux stopped early: {}", avErrorText(err));
        checkAv(av_write_trailer(out), "Completing the converted file");
        checkAv(avio_closep(&out->pb), "Closing the converted file");
        avformat_free_context(out);
    } catch (...) {
        avio_closep(&out->pb);
        avformat_free_context(out);
        std::error_code ec;
        if (created) fs::remove(output, ec);
        throw;
    }
    if (progress) progress(1.0);
}

Picture extractThumbnail(const fs::path& file, int maxWidth) {
    const auto input = openInput(file);
    const int stream = videoStream(input.get());
    const auto decoder = openDecoder(input->streams[stream]);
    if (input->duration > 0) seekTo(input.get(), decoder.get(), double(input->duration) / AV_TIME_BASE * 0.1);
    auto frame = decodeNext(input.get(), stream, decoder.get());
    if (!frame) {
        seekTo(input.get(), decoder.get(), 0);
        frame = decodeNext(input.get(), stream, decoder.get());
    }
    if (!frame) throw Error("No picture could be decoded");
    Picture p;
    p.size.width = std::min(maxWidth, frame->width);
    p.size.height = std::max(1, int(std::lround(double(frame->height) * p.size.width / frame->width)));
    p.bgra.resize(size_t(p.size.width) * p.size.height * 4);
    SwsContext* sws = sws_getContext(frame->width, frame->height, AVPixelFormat(frame->format), p.size.width, p.size.height,
                                     AV_PIX_FMT_BGRA, SWS_AREA, nullptr, nullptr, nullptr);
    if (!sws) throw Error("The picture could not be converted");
    const int* coefficients = sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(sws, coefficients, frame->color_range == AVCOL_RANGE_JPEG, coefficients, 1, 0, 1 << 16, 1 << 16);
    uint8_t* dst[] = {p.bgra.data()};
    const int stride[] = {p.size.width * 4};
    sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, stride);
    sws_freeContext(sws);
    return p;
}

void writePng(const fs::path& file, const Picture& picture) {
    ComScope com;
    ComPtr<IWICImagingFactory> factory;
    checkHr(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "Image encoder");
    ComPtr<IWICStream> stream;
    checkHr(factory->CreateStream(&stream), "Image stream");
    checkHr(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE), "The image file could not be created");
    ComPtr<IWICBitmapEncoder> encoder;
    checkHr(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "PNG encoder");
    checkHr(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "PNG encoder");
    ComPtr<IWICBitmapFrameEncode> frame;
    checkHr(encoder->CreateNewFrame(&frame, nullptr), "PNG frame");
    checkHr(frame->Initialize(nullptr), "PNG frame");
    checkHr(frame->SetSize(UINT(picture.size.width), UINT(picture.size.height)), "PNG size");
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    checkHr(frame->SetPixelFormat(&format), "PNG format");
    std::vector<uint8_t> row(size_t(picture.size.width) * 3);
    for (int y = 0; y < picture.size.height; ++y) {
        const uint8_t* src = picture.bgra.data() + size_t(y) * picture.size.width * 4;
        for (int x = 0; x < picture.size.width; ++x) std::copy_n(src + size_t(x) * 4, 3, row.data() + size_t(x) * 3);
        checkHr(frame->WritePixels(1, UINT(row.size()), UINT(row.size()), row.data()), "PNG data");
    }
    checkHr(frame->Commit(), "PNG frame");
    checkHr(encoder->Commit(), "PNG file");
}

fs::path uniquePath(const fs::path& wanted) {
    std::error_code ec;
    if (!fs::exists(wanted, ec)) return wanted;
    for (int i = 2;; ++i) {
        const auto candidate = wanted.parent_path() / std::format(L"{} ({}){}", wanted.stem().wstring(), i, wanted.extension().wstring());
        if (!fs::exists(candidate, ec)) return candidate;
    }
}

std::wstring timestampedName(const std::wstring& prefix) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::wstring clean;
    for (const wchar_t c : prefix) clean += (c < 32 || wcschr(L"<>:\"/\\|?*", c)) ? L'_' : c;
    while (!clean.empty() && (clean.back() == L' ' || clean.back() == L'.')) clean.pop_back();
    const auto stamp = std::format(L"{:04}-{:02}-{:02} {:02}-{:02}-{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return clean.empty() ? stamp : clean + L" " + stamp;
}

fs::path writeJournal(const fs::path& dir, const fs::path& recording, Container container) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    const auto file = dir / std::format(L"recording-{}-{}.journal", GetCurrentProcessId(), nowTicks());
    std::ofstream out(file, std::ios::binary);
    out << GetCurrentProcessId() << '\n' << int(container) << '\n' << pathUtf8(recording) << '\n';
    return file;
}

std::vector<JournalEntry> findInterrupted(const fs::path& dir) {
    std::vector<JournalEntry> list;
    std::error_code ec;
    for (const auto& item : fs::directory_iterator(dir, ec)) {
        if (item.path().extension() != L".journal") continue;
        std::string pid, container, path;
        {
            std::ifstream in(item.path(), std::ios::binary);
            std::getline(in, pid);
            std::getline(in, container);
            std::getline(in, path);
        }
        // Still being written by a live PixelCapture process?
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(strtoul(pid.c_str(), nullptr, 10)))) {
            wchar_t name[MAX_PATH];
            DWORD n = MAX_PATH, code = 0;
            const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE && QueryFullProcessImageNameW(h, 0, name, &n) &&
                               fs::path(name).filename().wstring().starts_with(L"PixelCapture");
            CloseHandle(h);
            if (alive) continue;
        }
        JournalEntry entry{item.path(), fs::path(toWide(path)), Container(std::clamp(atoi(container.c_str()), 0, 2))};
        if (fs::exists(entry.recording, ec) && fs::file_size(entry.recording, ec) > 0) list.push_back(std::move(entry));
        else fs::remove(item.path(), ec);
    }
    return list;
}

fs::path recoverRecording(const JournalEntry& entry) {
    auto stem = entry.recording.stem().wstring();
    const auto target = uniquePath(entry.recording.parent_path() / (stem + L" (recovered)" + fileExtension(entry.container)));
    remux(entry.recording, target);
    const auto check = verifyRecording(target);
    std::error_code ec;
    if (!check.ok) {
        fs::remove(target, ec);
        throw Error("The interrupted recording could not be repaired: " + check.problem);
    }
    fs::remove(entry.recording, ec);
    fs::remove(entry.journal, ec);
    return target;
}

}  // namespace pc
