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
#include <string>
#include <vector>

// STAR 2026-11-29: the HUD in widescreen (wide_hud.h).
namespace ps2x::vifmark
{
    bool hudBatch();      // ps2_vif1_interpreter.cpp: the VU1 run in hand draws one of the HUD's batches
    uint32_t batchKind(); // what it draws, as the game's side marked it (game_fixes.cpp: 1 = the HUD's, 2 = a backdrop picture)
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
            // the vertex's place in its texture: the qword in front of it that holds it (0: none), and its kind
            // (the GIF's register: 2 = ST, two floats; 3 = UV, two 10.4 numbers)
            uint32_t textureAt = 0;
            uint32_t textureKind = 0;
        };

        // The vertices (XYZ2 / XYZF2, with or without a kick) of a PATH1 packet of PACKED tags, and its primitive.
        // false: a kind of packet this does not read (REGLIST, IMAGE, a tag that runs past the end).
        bool read(const uint8_t *packet, uint32_t size, std::vector<Vertex> &vertices, uint32_t &prim)
        {
            vertices.clear();
            prim = 0xFFFFFFFFu;
            uint32_t at = 0, textureAt = 0, textureKind = 0;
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
                        {
                            vertices.push_back({at, static_cast<int>(w[0] & 0xFFFFu), static_cast<int>(w[1] & 0xFFFFu), textureAt, textureKind});
                            textureAt = textureKind = 0u;
                        }
                        else if (reg == 2u || reg == 3u)
                        {
                            textureAt = at;
                            textureKind = reg;
                        }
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
        // batchHook). A single piece as wide as the screen (a dimmer, a fade of the 2D layer) is left to cover it
        // all.
        constexpr uint32_t kQuadKick = 0x3C50u;
        constexpr int kLeft = 1728 * 16, kTop = 1824 * 16, kWidth = 640 * 16, kHeight = 448 * 16;

        // A quad of the 2D layer (four vertices, upright: every x is one of two) that crosses a side edge of the
        // game's screen is cut at the edge: the two vertices beyond it come to it, each with the texture's place
        // that lies there on the way to its partner at the same height. (A quad that is turned, or whose texture
        // places this cannot read, is left whole.)
        void cutQuad(uint8_t *packet, Vertex *quad, int x0, int x1, int edge, bool low)
        {
            const int beyond = low ? x0 : x1, inside = low ? x1 : x0;
            if (beyond == inside)
                return;
            Vertex *partner[4] = {nullptr, nullptr, nullptr, nullptr};
            for (int i = 0; i < 4; ++i)
            {
                if (quad[i].x != x0 && quad[i].x != x1)
                    return;
                if (quad[i].x != beyond)
                    continue;
                for (int k = 0; k < 4; ++k)
                    if (quad[k].x == inside && quad[k].y == quad[i].y)
                        partner[i] = &quad[k];
                if (!partner[i] || quad[i].textureAt == 0u || partner[i]->textureAt == 0u || quad[i].textureKind != partner[i]->textureKind)
                    return;
            }
            const double part = static_cast<double>(edge - inside) / static_cast<double>(beyond - inside); // of the way from the partner
            for (int i = 0; i < 4; ++i)
            {
                if (!partner[i])
                    continue;
                uint32_t mine[2], theirs[2];
                std::memcpy(mine, packet + quad[i].textureAt, 8);
                std::memcpy(theirs, packet + partner[i]->textureAt, 8);
                for (int c = 0; c < 2; ++c)
                {
                    if (quad[i].textureKind == 3u)
                    {
                        const double a = static_cast<double>(theirs[c] & 0x3FFFu), b = static_cast<double>(mine[c] & 0x3FFFu);
                        mine[c] = (mine[c] & ~0x3FFFu) | (static_cast<uint32_t>(a + (b - a) * part + 0.5) & 0x3FFFu);
                    }
                    else
                    {
                        float a = 0.0f, b = 0.0f;
                        std::memcpy(&a, &theirs[c], 4);
                        std::memcpy(&b, &mine[c], 4);
                        const float at = static_cast<float>(a + (b - a) * part);
                        std::memcpy(&mine[c], &at, 4);
                    }
                }
                std::memcpy(packet + quad[i].textureAt, mine, 8);
                quad[i].x = edge;
            }
        }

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
            const bool backdrop = ps2x::vifmark::batchKind() == 2u && vertices.size() % 4u == 0u;
            if (x1 - x0 >= 600 * px && !ps2x::vifmark::hudBatch() && !backdrop)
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
            // The game's 2D ends at the screen's edges; in the middle of a wider screen, what lay beyond them would
            // stand in the free space at the sides (a list's scroll bar parked beside the screen). So, for
            // everything but the HUD's batches, quad by quad (four vertices of the strip): a quad wholly beside the
            // screen stays where it is, and one that lies mostly beyond an edge is cut there (cutQuad).
            const bool quads = pivot == kLeft + kWidth / 2 && vertices.size() % 4u == 0u;
            // STAR_WIDE_QUAD_LOG=1 (a diagnostic): the batches that reach beyond the screen's right edge, quad by quad
            if (static const bool log = [] { const char *e = std::getenv("STAR_WIDE_QUAD_LOG"); return e && *e == '1'; }(); log && x1 > kLeft + kWidth)
            {
                static std::vector<std::string> seen; // (each kind once, the first eighty)
                if (seen.size() < 80u)
                {
                    std::string text;
                    for (size_t i = 0; i + 3u < vertices.size(); i += 4u)
                    {
                        char one[64];
                        std::snprintf(one, sizeof(one), " [%.0f %.0f %.0f %.0f]", vertices[i].x / 16.0 - 1728.0, vertices[i + 1u].x / 16.0 - 1728.0,
                                      vertices[i + 2u].x / 16.0 - 1728.0, vertices[i + 3u].x / 16.0 - 1728.0);
                        text += one;
                    }
                    if (std::find(seen.begin(), seen.end(), text) == seen.end())
                    {
                        seen.push_back(text);
                        std::printf("[wide] %zu vertices, prim %03x, y %.0f..%.0f:%s%c", vertices.size(), prim, y0 / 16.0 - 1824.0, y1 / 16.0 - 1824.0, text.c_str(), 10);
                    }
                }
            }
            // A backdrop picture (the title's: two pieces side by side, 512 and 128 wide, each the screen's height)
            // fills the wide screen: its full-height pieces keep their x, which spreads them over the whole width,
            // and grow by a third in height about the screen's middle, so the picture keeps its shape and loses
            // an eighth at the top and at the bottom. What lies on it (the logo, the menu, the texts) stays in the
            // middle like every menu. STAR_WIDE_BACKDROP=stretch (a test): the pieces keep their height (the picture
            // a third wider than it was painted); =off: the picture in the middle, with empty sides.
            static const int backdropWay = []
            {
                const char *v = std::getenv("STAR_WIDE_BACKDROP");
                return v && *v == 's' ? 1 : v && *v == 'o' ? 2 : 0;
            }();
            for (size_t i = 0; i < vertices.size(); ++i)
            {
                if (backdrop && backdropWay != 2 && i % 4u == 0u)
                {
                    const int top = std::min(std::min(vertices[i].y, vertices[i + 1u].y), std::min(vertices[i + 2u].y, vertices[i + 3u].y));
                    const int bottom = std::max(std::max(vertices[i].y, vertices[i + 1u].y), std::max(vertices[i + 2u].y, vertices[i + 3u].y));
                    if (top <= kTop + 2 * px && bottom >= kTop + kHeight - 2 * px)
                    {
                        const int middle = kTop + kHeight / 2;
                        for (size_t k = i; k < i + 4u && backdropWay == 0; ++k)
                        {
                            const int y = middle + ((vertices[k].y - middle) * 4) / 3;
                            uint32_t word = 0;
                            std::memcpy(&word, packet + vertices[k].at + 4, 4);
                            word = (word & 0xFFFF0000u) | (static_cast<uint32_t>(std::clamp(y, 0, 0xFFFF)) & 0xFFFFu);
                            std::memcpy(packet + vertices[k].at + 4, &word, 4);
                        }
                        i += 3u;
                        continue;
                    }
                }
                if (quads && i % 4u == 0u)
                {
                    const int q0 = std::min(std::min(vertices[i].x, vertices[i + 1u].x), std::min(vertices[i + 2u].x, vertices[i + 3u].x));
                    const int q1 = std::max(std::max(vertices[i].x, vertices[i + 1u].x), std::max(vertices[i + 2u].x, vertices[i + 3u].x));
                    if (q1 <= kLeft || q0 >= kLeft + kWidth)
                    {
                        i += 3u;
                        continue;
                    }
                    // (Cut only when most of it lies beyond the edge, a thing parked there with a corner showing. A
                    // plate that reaches over the edge by its end keeps the end: cut off in the middle of a wider
                    // picture it showed a straight edge where the 4:3 screen had its border, the title's NEW GAME.)
                    if (q0 < kLeft && kLeft - q0 > (q1 - q0) / 2)
                        cutQuad(packet, &vertices[i], q0, q1, kLeft, true);
                    if (q1 > kLeft + kWidth && q1 - (kLeft + kWidth) > (q1 - q0) / 2)
                        cutQuad(packet, &vertices[i], q0, q1, kLeft + kWidth, false);
                }
                const Vertex &v = vertices[i];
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
