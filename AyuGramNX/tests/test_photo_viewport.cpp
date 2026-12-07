#include "tg3ds/ui/photo_viewport.hpp"
#include "tg3ds/ui/image_decode.hpp"
#include "tg3ds/app/media_file_index.hpp"
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

namespace {
bool near(float a, float b) { return std::abs(a - b) < 0.01f; }
int probes = 0;
std::int64_t probe(const std::string&) { ++probes; return -1; }
}
int main(int argc, char** argv) {
    assert(argc == 2);
    using namespace tg3ds::ui;
    PhotoViewport v;
    v.set_image_size(1200, 600);
    auto r = v.image_rect();
    assert(near(r.width, 392) && near(r.height, 196));
    assert(near(r.x, 0) && near(r.y, 9));
    v.pan_by(9999, -9999);
    assert(near(v.image_rect().x, 0) && near(v.image_rect().y, 9));
    v.zoom_by(2);
    v.pan_by(9999, 9999);
    r = v.image_rect();
    assert(near(r.x, 0) && near(r.y, 0));
    v.pan_by(-99999, -99999);
    r = v.image_rect();
    assert(near(r.x + r.width, 392) && near(r.y + r.height, 214));
    v.zoom_by(9999);
    assert(v.zoom() == 8);
    v.zoom_by(0.0001f);
    assert(v.zoom() == 1 && near(v.image_rect().x, 0));
    v.set_image_size(100, 1000);
    v.zoom_by(2);
    v.pan_by(9999, 0);
    assert(near(v.image_rect().x, (392 - v.image_rect().width) / 2));
    v.reset();
    assert(v.zoom() == 1);
    v.zoom_by(std::numeric_limits<float>::quiet_NaN());
    assert(v.zoom() == 1);
    DecodedImage thumbnail, full;
    assert(decode_image_file(argv[1], thumbnail));
    assert(decode_photo_file(argv[1], full));
    assert(thumbnail.width == 320 && thumbnail.height == 160);
    assert(full.width == 1024 && full.height == 512);
    assert(full.texture_width == 1024 && full.texture_height == 512);
    assert(full.pixels[tiled_rgba8_index(100, 100, 1024)] == 0xe62d37ffU);
    assert(full.pixels[tiled_rgba8_index(900, 400, 1024)] == 0xf0cd23ffU);
    assert(full.pixels.size() * sizeof(std::uint32_t) <= 4 * 1024 * 1024);
    tg3ds::app::MediaFileIndex index;
    for (int i = 0; i < 10000; ++i) assert(index.size("missing", probe) == -1);
    assert(probes == 1);
    index.invalidate("missing");
    index.size("missing", probe);
    assert(probes == 2);
    for (int i = 0; i < 3000; ++i) index.size(std::to_string(i), probe);
    const int before = probes;
    index.size("missing", probe);
    assert(probes == before + 1); // Eviction restores actual-file inspection.
    std::cout << "PASS: zoom, pan boundaries, portrait, fit reset, 1024px decode, media probe reuse/invalidation\n";
}
