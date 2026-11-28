// A frame of one of the game's movies as a picture: see ps2x_launcher.h,
// movieFrame. The movie is a PlayStation 2 one (.PSS): an MPEG program stream
// whose video is MPEG-2, decoded here with the library the runtime plays
// movies with.
#include "ps2x_launcher.h"

#include <algorithm>
#include <fstream>

#if !defined(PS2X_HAS_FFMPEG)
#define PS2X_HAS_FFMPEG 0
#endif

#if PS2X_HAS_FFMPEG
extern "C"
{
#include <libavcodec/avcodec.h>
}
#endif

namespace ps2x::launcher
{
#if PS2X_HAS_FFMPEG
    namespace
    {
        constexpr size_t kMostRead = 12u << 20; // of the file from where the frame is looked for: some seconds of a movie
        constexpr size_t kHeadRead = 1u << 20;  // of the movie's start, for what its video says of itself

        std::vector<uint8_t> readAt(const std::filesystem::path &file, uint64_t offset, size_t most)
        {
            std::vector<uint8_t> bytes(most);
            std::ifstream in(file, std::ios::binary);
            in.seekg(static_cast<std::streamoff>(offset));
            in.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            bytes.resize(static_cast<size_t>(std::max<std::streamsize>(in.gcount(), 0)));
            return bytes;
        }

        // Where the start code 00 00 01 `code` first is in `bytes` from `from` on; its size if nowhere.
        size_t startCode(const std::vector<uint8_t> &bytes, uint8_t code, size_t from = 0)
        {
            for (size_t at = from; at + 4 <= bytes.size(); ++at)
                if (bytes[at] == 0 && bytes[at + 1] == 0 && bytes[at + 2] == 1 && bytes[at + 3] == code)
                    return at;
            return bytes.size();
        }

        // The video's bytes out of a program stream: the payloads of its
        // video packets (stream 0xE0), in order. A stream cut off anywhere is
        // read as far as it goes.
        std::vector<uint8_t> videoOf(const std::vector<uint8_t> &stream)
        {
            std::vector<uint8_t> video;
            const uint8_t *p = stream.data();
            const size_t size = stream.size();
            for (size_t at = 0; at + 6 <= size;)
            {
                if (p[at] != 0 || p[at + 1] != 0 || p[at + 2] != 1)
                {
                    ++at;
                    continue;
                }
                const uint8_t code = p[at + 3];
                if (code == 0xBA) // a pack's header: 14 bytes and its stuffing (MPEG-2), 12 (MPEG-1)
                {
                    if (at + 14 > size)
                        break;
                    at += (p[at + 4] & 0xC0) == 0x40 ? 14u + (p[at + 13] & 7u) : 12u;
                    continue;
                }
                if (code < 0xBB) // not a packet of the stream's: the video's own start codes, inside a payload cut short
                {
                    at += 4;
                    continue;
                }
                const size_t length = (static_cast<size_t>(p[at + 4]) << 8) | p[at + 5];
                const size_t end = std::min(at + 6 + length, size);
                if (code == 0xE0 && at + 9 <= end && (p[at + 6] & 0xC0) == 0x80)
                {
                    const size_t payload = at + 9 + p[at + 8]; // past the packet's own header
                    if (payload < end)
                        video.insert(video.end(), p + payload, p + end);
                }
                at = end;
            }
            return video;
        }

        uint8_t clamped(int value)
        {
            return static_cast<uint8_t>(std::clamp(value, 0, 255));
        }

        // A decoded frame (4:2:0, a television's range) as red, green, blue,
        // without the black bands a wide picture has above and below it.
        bool pictureOf(const AVFrame &frame, Picture *picture)
        {
            if (frame.format != AV_PIX_FMT_YUV420P || frame.width <= 0 || frame.height <= 0)
                return false;
            const auto rowIsBlack = [&](int y)
            {
                const uint8_t *row = frame.data[0] + static_cast<ptrdiff_t>(y) * frame.linesize[0];
                for (int x = 0; x < frame.width; ++x)
                    if (row[x] > 36)
                        return false;
                return true;
            };
            int top = 0, bottom = frame.height;
            while (top < bottom && rowIsBlack(top))
                ++top;
            while (bottom > top && rowIsBlack(bottom - 1))
                --bottom;
            if (bottom - top < 16)
                return false; // a black frame
            // a row more each side: the bands' edges are soft
            top = std::min(top + 2, bottom - 16);
            bottom = std::max(bottom - 2, top + 16);

            picture->width = frame.width;
            picture->height = bottom - top;
            picture->rgba.resize(static_cast<size_t>(picture->width) * static_cast<size_t>(picture->height) * 4u);
            uint8_t *out = picture->rgba.data();
            for (int y = top; y < bottom; ++y)
            {
                const uint8_t *luma = frame.data[0] + static_cast<ptrdiff_t>(y) * frame.linesize[0];
                const uint8_t *blue = frame.data[1] + static_cast<ptrdiff_t>(y / 2) * frame.linesize[1];
                const uint8_t *red = frame.data[2] + static_cast<ptrdiff_t>(y / 2) * frame.linesize[2];
                for (int x = 0; x < frame.width; ++x)
                {
                    const int c = 298 * (luma[x] - 16), d = blue[x / 2] - 128, e = red[x / 2] - 128;
                    *out++ = clamped((c + 409 * e + 128) >> 8);
                    *out++ = clamped((c - 100 * d - 208 * e + 128) >> 8);
                    *out++ = clamped((c + 516 * d + 128) >> 8);
                    *out++ = 255;
                }
            }
            return true;
        }
    }

    bool movieFrame(const std::filesystem::path &file, uint64_t start, uint64_t skip, int frame, Picture *picture)
    {
        constexpr uint8_t kSequence = 0xB3, kGroup = 0xB8;
        // What the video says of itself (its size, its rate) stands once, at
        // the movie's start: the sequence header, up to the first group of
        // pictures. Then the pictures, from the first group that starts
        // `skip` bytes in or later: a group starts with a whole picture.
        std::vector<uint8_t> video = videoOf(readAt(file, start, kHeadRead));
        const size_t header = startCode(video, kSequence), firstGroup = startCode(video, kGroup, header);
        if (firstGroup >= video.size())
            return false;
        video.erase(video.begin() + static_cast<ptrdiff_t>(firstGroup), video.end());
        video.erase(video.begin(), video.begin() + static_cast<ptrdiff_t>(header));
        {
            const std::vector<uint8_t> pictures = videoOf(readAt(file, start + skip, kMostRead));
            const size_t group = startCode(pictures, kGroup);
            if (group >= pictures.size())
                return false;
            video.insert(video.end(), pictures.begin() + static_cast<ptrdiff_t>(group), pictures.end());
        }
        const size_t videoSize = video.size();
        video.resize(videoSize + AV_INPUT_BUFFER_PADDING_SIZE, 0); // the decoder reads a little past the end

        const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_MPEG2VIDEO);
        AVCodecParserContext *parser = codec ? av_parser_init(codec->id) : nullptr;
        AVCodecContext *context = codec ? avcodec_alloc_context3(codec) : nullptr;
        AVPacket *packet = av_packet_alloc();
        AVFrame *decoded = av_frame_alloc();
        bool found = false;
        if (parser && context && packet && decoded && avcodec_open2(context, codec, nullptr) >= 0)
        {
            int seen = 0;
            // The frames the decoder has ready; true once the one wanted is among them.
            const auto take = [&]
            {
                while (!found && avcodec_receive_frame(context, decoded) >= 0)
                    if (seen++ == frame)
                        found = pictureOf(*decoded, picture);
                return found || seen > frame;
            };
            bool done = false;
            for (size_t at = 0; at < videoSize && !done;)
            {
                uint8_t *data = nullptr;
                int size = 0;
                const int used = av_parser_parse2(parser, context, &data, &size, video.data() + at,
                                                  static_cast<int>(std::min<size_t>(videoSize - at, 1u << 20)),
                                                  AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
                if (used < 0)
                    break;
                at += static_cast<size_t>(used);
                if (size == 0)
                    continue;
                packet->data = data;
                packet->size = size;
                if (avcodec_send_packet(context, packet) >= 0)
                    done = take();
            }
            if (!done && avcodec_send_packet(context, nullptr) >= 0) // the stream's end: what the decoder still holds
                take();
        }
        av_frame_free(&decoded);
        av_packet_free(&packet);
        if (parser)
            av_parser_close(parser);
        avcodec_free_context(&context);
        return found;
    }
#else
    // Built without the movie decoder (PS2X_ENABLE_FFMPEG=OFF): no picture.
    bool movieFrame(const std::filesystem::path &, uint64_t, uint64_t, int, Picture *)
    {
        return false;
    }
#endif
}
