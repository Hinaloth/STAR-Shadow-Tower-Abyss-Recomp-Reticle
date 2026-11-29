#include "star/wide_hud.h"

#include "star/live_settings.h"

#include "runtime/ps2_vu1_hooks.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

// STAR 2026-11-29: the HUD in widescreen (wide_hud.h).
namespace ps2x::vifmark
{
    bool hudBatch(); // ps2_vif1_interpreter.cpp: the VU1 run in hand draws one of the HUD's batches
}

namespace star
{
    namespace
    {
        ps2x::vu1hooks::Path1Filter g_next = nullptr; // the filter that was there before (shadow_volumes.cpp's test)

        struct Vertex
        {
            uint32_t at; // the qword's place in the packet
            int x, y;    // GS units: 16 to a pixel, the screen from 1728 x 1824
        };

        // The vertices (XYZ2 / XYZF2, with or without a kick) of a PATH1 packet of PACKED tags, and its primitive.
        // false: a kind of packet this does not read (REGLIST, IMAGE, a tag that runs past the end).
        bool read(const uint8_t *packet, uint32_t size, std::vector<Vertex> &vertices, uint32_t &prim)
        {
            vertices.clear();
            prim = 0xFFFFFFFFu;
            uint32_t at = 0;
            while (at + 16u <= size)
            {
                uint64_t lo = 0, hi = 0;
                std::memcpy(&lo, packet + at, 8);
                std::memcpy(&hi, packet + at + 8, 8);
                at += 16u;
                const uint32_t loops = static_cast<uint32_t>(lo & 0x7FFFu);
                const bool last = ((lo >> 15) & 1u) != 0u;
                if ((lo >> 46) & 1u)
                    prim = static_cast<uint32_t>((lo >> 47) & 0x7FFu);
                if (((lo >> 58) & 3u) != 0u)
                    return false;
                uint32_t count = static_cast<uint32_t>((lo >> 60) & 15u);
                if (count == 0u)
                    count = 16u;
                if (static_cast<uint64_t>(at) + static_cast<uint64_t>(loops) * count * 16u > size)
                    return false;
                for (uint32_t loop = 0; loop < loops; ++loop)
                    for (uint32_t r = 0; r < count; ++r, at += 16u)
                    {
                        const uint32_t reg = static_cast<uint32_t>((hi >> (4u * r)) & 15u);
                        uint32_t w[4];
                        std::memcpy(w, packet + at, 16);
                        if (reg == 4u || reg == 5u || reg == 0xCu || reg == 0xDu)
                            vertices.push_back({at, static_cast<int>(w[0] & 0xFFFFu), static_cast<int>(w[1] & 0xFFFFu)});
                        else if (reg == 0u)
                            prim = w[0] & 0x7FFu;
                        else if (reg == 0xEu && (w[2] & 0xFFu) == 0u)
                            prim = w[0] & 0x7FFu;
                    }
                if (last)
                    break;
            }
            return true;
        }

        // STAR_PATH1_LOG=<seconds> (a diagnostic): what every XGKICK place of the VU1 programs sends, by its address: how many
        // packets a second, the primitive, and the box of the vertices in screen pixels of the first few that differ.
        void log(const uint8_t *packet, uint32_t size, uint32_t kickPc)
        {
            struct Seen
            {
                uint64_t packets = 0;
                int shown = 0;
                int x0 = 0, x1 = 0;
            };
            static std::map<uint32_t, Seen> seen;
            static std::mutex mutex; // (a frame's passes run on several threads: runtime/ps2_pass_helpers.h)
            std::lock_guard<std::mutex> lock(mutex);
            static std::vector<Vertex> vertices;
            uint32_t prim = 0;
            Seen &one = seen[kickPc];
            ++one.packets;
            if (one.shown >= 40 || !read(packet, size, vertices, prim) || vertices.empty())
                return;
            int x0 = 1 << 30, x1 = -(1 << 30), y0 = 1 << 30, y1 = -(1 << 30);
            for (const Vertex &v : vertices)
            {
                x0 = std::min(x0, v.x);
                x1 = std::max(x1, v.x);
                y0 = std::min(y0, v.y);
                y1 = std::max(y1, v.y);
            }
            if (one.shown > 0 && std::abs(one.x0 - x0) < 64 && std::abs(one.x1 - x1) < 64)
                return;
            one.x0 = x0;
            one.x1 = x1;
            ++one.shown;
            uint32_t z = 0;
            std::memcpy(&z, packet + vertices[0].at + 8, 4);
            std::printf("[path1] kick %04x: prim %03x, %zu vertices, x %.1f..%.1f y %.1f..%.1f, z %08x, %u bytes%c", kickPc, prim, vertices.size(),
                        x0 / 16.0 - 1728.0, x1 / 16.0 - 1728.0, y0 / 16.0 - 1824.0, y1 / 16.0 - 1824.0, z, size, 10);
        }

        // The 2D program (VU1 0x3c30: the game's quads, FUN_00155db0 and the HUD's, menus' and texts' own builders) kicks
        // at 0x3c50. What it sends, seen with STAR_PATH1_LOG:
        //   - the full-screen passes: one large triangle, z 0 (glow, the filters, fades): left alone;
        //   - the 2D layer: triangle strips of four vertices a quad, z 0x10. In play the bars and the row of souls or
        //     ammunition in the top left corner (from 17, 16; the row can run nearly the whole width, in several
        //     batches) and the figure in the bottom right one (to 619, 432); the pause menu and every text are more
        //     of them, one packet a piece or a string; some lie wholly off the screen (drawn into a part of GS memory
        //     used as a texture later): left alone.
        // Shown at 16:9 a pixel is a third wider than it was made for. So every x of the 2D layer is brought to three
        // quarters of its distance from a fixed line: the screen's middle for everything (menus and texts keep their
        // layout, in the middle 4:3 of the screen), the screen's own edge for the HUD's batches (they stay in their
        // corners). Which batches are the HUD's is told by the game's side, where they are made (game_fixes.cpp,
        // markHudBatch). A single piece as wide as the screen (a dimmer, a fade of the 2D layer) is left to cover it
        // all.
        constexpr uint32_t kQuadKick = 0x3C50u;
        constexpr int kLeft = 1728 * 16, kTop = 1824 * 16, kWidth = 640 * 16, kHeight = 448 * 16;

        void narrow(uint8_t *packet, uint32_t size)
        {
            thread_local std::vector<Vertex> vertices; // (per thread: a frame's passes run on several, runtime/ps2_pass_helpers.h)
            uint32_t prim = 0;
            if (!read(packet, size, vertices, prim) || vertices.size() < 4u)
                return;
            uint32_t z = 0;
            std::memcpy(&z, packet + vertices[0].at + 8, 4);
            if (z != 0x10u)
                return;
            int x0 = 1 << 30, x1 = -(1 << 30), y0 = 1 << 30, y1 = -(1 << 30);
            for (const Vertex &v : vertices)
            {
                x0 = std::min(x0, v.x);
                x1 = std::max(x1, v.x);
                y0 = std::min(y0, v.y);
                y1 = std::max(y1, v.y);
            }
            const int px = 16;
            if (x1 <= kLeft || x0 >= kLeft + kWidth || y1 <= kTop || y0 >= kTop + kHeight)
                return; // wholly off the screen
            if (x1 - x0 >= 600 * px && !ps2x::vifmark::hudBatch())
                return; // as wide as the screen (not the HUD's row of souls or ammunition, which can be)
            // The HUD's own batches go to their screen edge:
            // the row along the top (bars, souls, a weapon's ammunition: it can run nearly the whole width, in
            // several batches) and whatever begins in the left half to the left, the rest (the figure) to the right.
            // Everything else to the middle.
            int pivot = kLeft + kWidth / 2;
            if (ps2x::vifmark::hudBatch())
                pivot = (y1 < kTop + 110 * px || x0 < kLeft + kWidth / 2) ? kLeft : kLeft + kWidth;
            // STAR_HUD_LOG=1 (a diagnostic): the boxes of the HUD's batches, the first sixty that differ
            if (static const bool log = [] { const char *e = std::getenv("STAR_HUD_LOG"); return e && *e >= '1'; }(); log && ps2x::vifmark::hudBatch())
            {
                static std::vector<std::pair<int, int>> seen;
                const std::pair<int, int> one{x0 * 4096 + y0 / 16, x1 * 4096 + y1 / 16};
                if (seen.size() < 60u && std::find(seen.begin(), seen.end(), one) == seen.end())
                {
                    seen.push_back(one);
                    std::printf("[hud] a HUD batch of %zu vertices, x %.1f..%.1f y %.1f..%.1f: to the %s%c", vertices.size(), x0 / 16.0 - 1728.0,
                                x1 / 16.0 - 1728.0, y0 / 16.0 - 1824.0, y1 / 16.0 - 1824.0, pivot == kLeft ? "left" : "right", 10);
                }
            }
            for (const Vertex &v : vertices)
            {
                const int x = pivot + ((v.x - pivot) * 3) / 4;
                uint32_t word = 0;
                std::memcpy(&word, packet + v.at, 4);
                word = (word & 0xFFFF0000u) | (static_cast<uint32_t>(std::clamp(x, 0, 0xFFFF)) & 0xFFFFu);
                std::memcpy(packet + v.at, &word, 4);
            }
        }

        void filter(uint8_t *packet, uint32_t size, uint32_t source, const uint8_t *vuData, uint32_t vuSize, uint32_t kickPc,
                    std::vector<uint8_t> &before, std::vector<uint8_t> &extra)
        {
            if (g_next)
                g_next(packet, size, source, vuData, vuSize, kickPc, before, extra);
            // STAR_WIDE_HUD=0: the 2D as the game sends it (stretched at 16:9, as on a PS2)
            static const bool on = [] { const char *v = std::getenv("STAR_WIDE_HUD"); return !(v && *v == '0'); }();
            if (on && kickPc == kQuadKick && live().wideNow.load(std::memory_order_relaxed))
                narrow(packet, size);
            // STAR_PATH1_LOG=<seconds>: from that many seconds after the start
            static const double logFrom = [] { const char *v = std::getenv("STAR_PATH1_LOG"); return v && *v ? std::atof(v) : -1.0; }();
            static const auto began = std::chrono::steady_clock::now();
            if (logFrom >= 0.0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() >= logFrom)
                log(packet, size, kickPc);
        }
    }

    void installWideHud()
    {
        g_next = ps2x::vu1hooks::path1Filter();
        ps2x::vu1hooks::setPath1Filter(&filter);
    }
}
