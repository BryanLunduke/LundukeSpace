// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Dev tool: paint the Kestrel with draw_icon() at 16, 32, 48 and 256 px and
// pack those frames into a Windows .ico (PNG images inside the ICO). The
// committed file is data/windows/lunduke-space.ico; regenerate it with:
//
//   meson compile -C build make-icon
//   ./build/tools/make-icon data/windows/lunduke-space.ico

#include "draw.hpp"

#include <cairo.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

cairo_status_t png_write(void *user, const unsigned char *data, unsigned int length)
{
    auto *buf = static_cast<std::vector<uint8_t> *>(user);
    buf->insert(buf->end(), data, data + length);
    return CAIRO_STATUS_SUCCESS;
}

std::vector<uint8_t> png_icon(int size)
{
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    cairo_t *cr = cairo_create(surf);
    space::draw_icon(cr, size);
    cairo_destroy(cr);
    cairo_surface_flush(surf);
    std::vector<uint8_t> png;
    const cairo_status_t st = cairo_surface_write_to_png_stream(surf, png_write, &png);
    cairo_surface_destroy(surf);
    if (st != CAIRO_STATUS_SUCCESS) {
        std::cerr << "png encode failed: " << cairo_status_to_string(st) << "\n";
        png.clear();
    }
    return png;
}

bool write_ico(const std::string &path, const std::vector<std::pair<int, std::vector<uint8_t>>> &images)
{
    // ICONDIR + one ICONDIRENTRY per image, then the PNG payloads.
    // Width/height 0 means 256, as the ICO format specifies.
    const uint16_t count = static_cast<uint16_t>(images.size());
    uint32_t offset = 6u + 16u * count;
    std::vector<uint8_t> out;
    auto put16 = [&](uint16_t v) { out.push_back(uint8_t(v)); out.push_back(uint8_t(v >> 8)); };
    auto put32 = [&](uint32_t v) {
        out.push_back(uint8_t(v));
        out.push_back(uint8_t(v >> 8));
        out.push_back(uint8_t(v >> 16));
        out.push_back(uint8_t(v >> 24));
    };
    put16(0);
    put16(1);
    put16(count);
    for (const auto &im : images) {
        const int size = im.first;
        out.push_back(size >= 256 ? 0 : uint8_t(size));
        out.push_back(size >= 256 ? 0 : uint8_t(size));
        out.push_back(0);
        out.push_back(0);
        put16(1);
        put16(32);
        put32(uint32_t(im.second.size()));
        put32(offset);
        offset += uint32_t(im.second.size());
    }
    for (const auto &im : images) out.insert(out.end(), im.second.begin(), im.second.end());
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char *>(out.data()), std::streamsize(out.size()));
    return bool(f);
}

}  // namespace

int main(int argc, char **argv)
{
    const std::string path = argc > 1 ? argv[1] : "data/windows/lunduke-space.ico";
    const int sizes[] = {16, 32, 48, 256};
    std::vector<std::pair<int, std::vector<uint8_t>>> images;
    for (int size : sizes) {
        auto png = png_icon(size);
        if (png.empty()) return 1;
        images.push_back({size, std::move(png)});
    }
    if (!write_ico(path, images)) {
        std::cerr << "could not write " << path << "\n";
        return 1;
    }
    std::cout << "wrote " << path << " (16, 32, 48, 256)\n";
    return 0;
}
