#include "tg3ds/ui/audio_decoder.hpp"
#include "tg3ds/ui/gif_player.hpp"
#include "tg3ds/ui/media_format.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>

using namespace tg3ds::ui;
int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string root = argv[1];
    for (const auto& name : {"mp3.mp3", "opus.ogg", "vorbis.ogg", "pcm1.wav", "pcm2.wav"}) {
        const std::string path = root + "/" + name;
        assert(media_format_is_audio(inspect_media_file(path).format));
        AudioDecoder decoder; std::string error;
        if (!decoder.open(path, error)) { std::cerr << name << ": " << error << '\n'; return 1; }
        std::array<std::int16_t, 9600> pcm{};
        std::int64_t samples = 0, energy = 0;
        for (int iteration = 0; iteration < 1000; ++iteration) {
            const int got = decoder.read_stereo(pcm.data(), 4800, error);
            if (got < 0) { std::cerr << name << ": " << error << '\n'; return 1; }
            if (got == 0) break;
            assert(got <= 4800);
            samples += got;
            for (int i = 0; i < got * 2; ++i) energy += std::abs(static_cast<int>(pcm[i]));
        }
        assert(samples >= decoder.sample_rate() * 9 / 10);
        assert(samples <= decoder.sample_rate() * 12 / 10);
        assert(energy > 0);
        assert(decoder.progress() >= 0.9f);
        decoder.close(); assert(decoder.read_stereo(pcm.data(), 4800, error) == 0);
        std::cout << name << ": " << samples << " frames decoded\n";
    }
    {
        AudioDecoder decoder; std::string error; std::array<std::int16_t, 9600> pcm{};
        assert(inspect_media_file(root + "/large.wav").bytes > 8 * 1024 * 1024);
        assert(decoder.open(root + "/large.wav", error));
        assert(decoder.read_stereo(pcm.data(), 4800, error) == 4800);
        assert(decoder.progress() < 0.01f);
        assert(!decoder.open(root + "/animation.gif", error));
        assert(!error.empty());
    }
    {
        GifPlayer gif; std::string error; DecodedImage image;
        assert(gif.load_file(root + "/animation.gif", error));
        std::uint64_t previous = 0; int different = 0, frames = 0;
        std::size_t maximum_memory = 0;
        while (gif.next_frame(image, error)) {
            assert(image.width == 16 && image.height == 16);
            std::uint64_t hash = 1;
            for (const auto pixel : image.pixels) hash = hash * 33 + pixel;
            if (frames && hash != previous) ++different;
            previous = hash; ++frames;
            maximum_memory = std::max(maximum_memory, gif.memory_bytes());
            assert(frames < 10);
        }
        assert(error.empty() && frames == 4 && different > 0);
        assert(maximum_memory < 128 * 1024);
        for (int cycle = 0; cycle < 20; ++cycle) {
            assert(gif.restart());
            for (int i = 0; i < 4; ++i) assert(gif.next_frame(image, error));
            assert(gif.memory_bytes() <= maximum_memory);
        }
        std::cout << "GIF: 4 changing frames; 20 replays with stable memory\n";
    }
    {
        std::array<unsigned char, 13> huge{'G','I','F','8','9','a',0xff,0xff,0xff,0xff};
        const std::string path = root + "/oversized.gif";
        { std::ofstream output(path, std::ios::binary); output.write(reinterpret_cast<const char*>(huge.data()), huge.size()); }
        GifPlayer gif; std::string error;
        assert(!gif.load_file(path, error));
        assert(gif.memory_bytes() == 0 && !error.empty());
        std::array<unsigned char, 12> mp4{0,0,0,12,'f','t','y','p','i','s','o','m'};
        assert(media_format_from_header(mp4.data(), mp4.size()) == MediaFormat::Mp4);
        assert(!media_format_is_audio(MediaFormat::Mp4));
        assert(!media_format_is_image(MediaFormat::Mp4));
    }
    std::cout << "Media decode tests passed\n";
}
