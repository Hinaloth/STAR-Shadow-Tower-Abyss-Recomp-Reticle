#include "star/options.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace star::options
{
    namespace
    {
        const std::vector<Choice> kOnOff = {{"off", "Off"}, {"on", "On"}};
        // The sliders' warning above 100% (the user's words, 2026-11-26).
        constexpr const char *kFastCamera =
            "Going above 100% may introduce unwanted or unexpected behaviors, because the game's camera was never meant to "
            "move fast. It also removes much of the challenge of the original game: going above 100% is not recommended.";
        constexpr const char *kWideView =
            "A wider view shows more, but everything looks smaller and farther away than it is: reach and distance in melee "
            "are harder to judge. The game was balanced for the default.";

        // The wording (2026-11-26, the user's "streamlining the wording"): a short label, one or two plain sentences under
        // it. Presets: Original, Remastered, STAR. The fallbacks (an option without a line in the file) are the STAR
        // preset's, so that a fresh install starts on it (the user's choice, 2026-11-26); but see withFallbacks for
        // files from before 0.9.2 and for widescreen.
        std::vector<Option> makeTable()
        {
            std::vector<Option> t;
            // ---- Graphics ----
            t.push_back({"resolution", Page::Graphics, "Picture", "Resolution", "3x suits a 1080p screen, 4x a 1440p one.",
                         {{"1", "1x  640x448 (the PS2's own)"},
                          {"2", "2x  1280x896"},
                          {"3", "3x  1920x1344"},
                          {"4", "4x  2560x1792"},
                          {"5", "5x  3200x2240"},
                          {"6", "6x  3840x2688"}},
                         false, "3", {"1", "3", "3"}});
            // (2026-11-29, after players asked: the game's own 16:9 mode, shown at 16:9. On in the STAR preset only (the
            // user's word for 0.9.2); without a line it is off: a settings file of the player's own from before 0.9.2
            // keeps its 4:3. One switch with the game's own SCREEN RATIO option: game_fixes.cpp, optionsApplyHook.)
            t.push_back({"widescreen", Page::Graphics, "Picture", "Widescreen (16:9)",
                         "Fills a 16:9 screen: the view keeps its height and shows more at the sides. The HUD stays in its "
                         "corners; menus and text keep their shape in the middle of the screen. The same switch as SCREEN "
                         "RATIO in the game's own options.",
                         kOnOff, true, "off", {"off", "off", "on"}});
            t.push_back({"fxaa", Page::Graphics, "Picture", "FXAA", "Smooths the jagged edges that are left. Softens the picture slightly.", kOnOff,
                         true, "on", {"off", "on", "on"}});
            // (2026-12-02, the user's: in the launcher too. They were test switches of the F2 menu, not saved, and off.)
            t.push_back({"trilinear_filtering", Page::Graphics, "Picture", "Trilinear filtering",
                         "Textures blend into smaller copies of themselves with distance, so far-off floors and walls shimmer "
                         "less (forced mipmaps; the game itself has none).",
                         kOnOff, true, "off", {"off", "off", "off"}});
            t.push_back({"anisotropic_filtering", Page::Graphics, "Picture", "16x anisotropic filtering",
                         "Textures on floors and walls seen at a slant stay sharp instead of smeared.", kOnOff, true, "off",
                         {"off", "off", "off"}});
            // (2026-11-26, the user's: "most people will be looking for a checkbox that says 60fps": Smooth motion became
            // Framerate, and In-between pictures shows only under Unlocked. The file keeps smooth_60fps = on / off.)
            t.push_back({"smooth_60fps", Page::Graphics, "Picture", "Framerate", "",
                         {{"off", "30fps", "The game's own 30 pictures a second."},
                          {"on", "Unlocked",
                           "In-between pictures for the camera and everything that moves, up to your screen's refresh rate."}},
                         false, "on", {"off", "on", "on"}});
            t.push_back({"smooth_pictures", Page::Graphics, "Picture", "In-between pictures",
                         "Every refresh is the smoothest; in heavy scenes the PC may not keep up.",
                         {{"auto", "Auto (as many as there is time for)"},
                          {"1", "Every refresh"},
                          {"2", "Every 2nd refresh"},
                          {"3", "Every 3rd refresh"},
                          {"4", "Every 4th refresh"}},
                         false, "auto", {nullptr, nullptr, nullptr}, false, {}, "smooth_60fps"});
            t.push_back({"sharp_shadows", Page::Graphics, "Shadows", "Sharp shadows",
                         "The game draws shadows into a small buffer and stretches it, which gives them stepped edges. On: drawn at the "
                         "full resolution.",
                         kOnOff, true, "on", {"off", "on", "on"}});
            t.push_back({"near_shadows", Page::Graphics, "Shadows", "Close-up creature shadows",
                         "The game hides a creature's shadow when it is right beside you and shortens it when the light is behind you. "
                         "On: drawn in full.",
                         kOnOff, true, "on", {"off", "on", "on"}});
            t.push_back({"self_shadows", Page::Graphics, "Shadows", "Self-shadows",
                         "The game's self-shadows are very buggy: hard patches on creatures' bodies that jump around as they breathe and "
                         "flicker as you move. None gives the cleanest picture (best with Sharp shadows on); creatures still cast "
                         "shadows on the ground, walls and others.",
                         {{"on", "As the game draws them"}, {"off", "None"}}, false, "off", {"on", "off", "off"}});
            t.push_back({"shadow_walls", Page::Graphics, "Shadows", "Shadows stop at walls",
                         "The game's creature shadows pass through pillars and walls, so the same shadow shows again on the far side and "
                         "on the ground behind. On: a shadow stops at the first surface in its way (scenery on screen only).",
                         kOnOff, true, "on", {"off", "off", "on"}});
            t.push_back({"flicker_filter", Page::Graphics, "Effects", "Flicker filter",
                         "The game blends each line with the one above, made for CRT TVs. On a modern screen it only blurs.", kOnOff, true,
                         "off", {"on", "off", "off"}});
            t.push_back({"glow", Page::Graphics, "Effects", "Glow", "The game's soft glow over the picture.", kOnOff, true, "on",
                         {"on", "on", "on"}});
            // (2026-12-02, the user's: a CRT filter under Graphics, the number of lines an option of its own ("I like the
            // way the TV with 224 lines look"), and looks after real sets the user named: their specs from crtdatabase.com
            // and Ikegami's brochure. The renderer's look numbers: crtLook below; the shader: present.glsl, ps_filter_crt.
            // Off in every preset. Under Effects since the Graphics page has sub-tabs; the plain Monitor look taken out
            // at the user's word, 2026-12-02.)
            t.push_back({"crt_filter", Page::Graphics, "Effects/CRT", "CRT filter",
                         "Draws the picture as an old CRT screen shows it: its lines, the pattern of its phosphors and, for some, "
                         "the curve of its glass.",
                         {{"off", "Off"},
                          {"tv", "TV", "A home TV: a soft picture, slot mask, glow and a slightly curved screen."},
                          {"trinitron", "Sony KV-27FS120",
                           "Sony's 27\" FD Trinitron WEGA home TV: a flat screen, aperture grille stripes, crisp edges and a cool "
                           "white."},
                          {"jvc", "JVC D-Series",
                           "JVC's 27\" D-Series home TVs (AV-27D302, AV-27D305): a curved screen, slot mask, a very sharp "
                           "picture, strong reds and a cool white."},
                          {"pvm", "Sony PVM-14M2U",
                           "Sony's 14\" professional video monitor: a fine aperture grille, sharp lines and neutral colours."},
                          {"ikegami", "Ikegami TM14-20R",
                           "Ikegami's 14\" broadcast monitor: a fine dot mask, sharp lines and broadcast-standard colours."},
                          {"scanlines", "Scanlines only", "The lines alone, without a phosphor pattern or a curve."}},
                         false, "off", {"off", "off", "off"}});
            t.push_back({"crt_lines", Page::Graphics, "Effects/CRT", "CRT lines", "",
                         {{"224", "224 (bold)", "Half the game's 448 lines, each twice as tall: bold lines that look even on any screen."},
                          {"448", "448 (fine)",
                           "One for each of the game's lines. On a 1080p screen they can show faint bands; best at 1440p and 4K."}},
                         false, "224", {nullptr, nullptr, nullptr}});
            // ---- Gameplay ----
            // (2026-11-29, the user's: on the Gameplay page, and in degrees, "since that's what players understand best".
            // The file's number is degrees across a 4:3 screen, 75 = the game's own; the slider shows them for the screen
            // as it is: viewText.)
            t.push_back({"fov", Page::Gameplay, "View", "Field of view",
                         "How much of the world the view takes in, in degrees from the screen's left edge to its right.", {}, false,
                         "75", {nullptr, nullptr, nullptr}, false, {55, 110, "%d", 75, kWideView, nullptr, true}});
            t.push_back({"text_fixes", Page::Gameplay, "Text", "Text fixes",
                         "Fixes overlapping and broken text in the English patch: Item Repair's cost line, and a broken letter in four "
                         "item texts (Yin-Yang Charm, Hide Gloves, Stun Gun, S&W No. 2). The wording stays as it is.",
                         kOnOff, true, "on", {"off", "on", "on"}});
            // (2026-11-26, the user's: "what it does isn't really clear ... can the language be simplified a bit, as well as
            // add a note that says it's recommended". Was "Late input"; the file keeps late_input.)
            t.push_back({"late_input", Page::Gameplay, "Controls", "Reduced input lag",
                         "Your controls respond sooner: about 45 ms less delay between pressing a button and seeing it happen. It "
                         "never slows the game down. (recommended)",
                         kOnOff, true, "on", {"off", "on", "on"}});
            t.push_back({"analog_aim", Page::Gameplay, "Aiming", "True analog aiming",
                         "The right stick turns and tilts the view smoothly, by how far it is pushed, instead of in steps. For the control "
                         "types that look with the right stick (Type 4; Type 3 for up and down).",
                         kOnOff, true, "on", {"off", "on", "on"}});
            t.push_back({"aim_turn_speed", Page::Gameplay, "Aiming", "Turning speed", "With the stick pushed all the way.", {}, false, "100",
                         {nullptr, nullptr, nullptr}, false, {75, 300, "%d%%", 100, kFastCamera, "%d%% (PS2 Default)"}});
            t.push_back({"aim_look_speed", Page::Gameplay, "Aiming", "Up and down speed", "", {}, false, "100", {nullptr, nullptr, nullptr},
                         false, {75, 300, "%d%%", 100, kFastCamera, "%d%% (PS2 Default)"}});
            // ---- Experimental ----
            t.push_back({"mouse_keyboard", Page::Experimental, "Mouse and keyboard", "Mouse and keyboard",
                         "Click the game to give it the mouse; Alt+Tab or the F2 menu take it back. A controller keeps working. "
                         "The controls:",
                         kOnOff, true, "on", {"off", "off", "on"}});
            t.push_back({"mouse_sensitivity", Page::Experimental, "Mouse and keyboard", "Mouse sensitivity", "", {}, false, "100",
                         {nullptr, nullptr, nullptr}, false, {25, 400, "%d%%", 100, kFastCamera}});
            t.push_back({"mouse_live_view", Page::Experimental, "Mouse and keyboard", "Low-delay mouse look",
                         "Every picture shown follows the mouse. Off: the view turns in the game's 30 steps a second, about 50 ms later. "
                         "Needs Framerate: Unlocked.",
                         kOnOff, true, "on", {nullptr, nullptr, nullptr}});
            t.push_back({"mouse_invert_y", Page::Experimental, "Mouse and keyboard", "Invert mouse up and down", "", kOnOff, true, "off",
                         {nullptr, nullptr, nullptr}});
            t.push_back({"gun_button", Page::Experimental, "Mouse and keyboard", "Gun (right button)", "",
                         {{"toggle", "Toggle: press to aim, press again to holster"}, {"hold", "Hold: out while the button is down"}}, false,
                         "toggle", {nullptr, nullptr, nullptr}});
            t.push_back({"melee_swings", Page::Experimental, "Mouse and keyboard", "Sword swings", "",
                         {{"direction", "Camera-based directional swings",
                           "The left button swings the way the view last moved; a small arrow shows which way. Think Mount & Blade, "
                           "Chivalry, etc."},
                          {"flick", "Hold the right button and flick the mouse",
                           "Holding the right button keeps the view still; flick the mouse left, right, up or down to swing."},
                          {"buttons", "Binds for each swing",
                           "Left button: right to left. Right button: left to right. Wheel up: stab. Wheel down: overhead. Tab then "
                           "switches weapons instead of the wheel. (recommended)"}},
                         false, "buttons", {nullptr, nullptr, nullptr}});
            t.push_back({"mouse_slowdown", Page::Experimental, "Mouse and keyboard", "Turning slow-downs",
                         "How much the game's slow-downs of turning (ailments, a heavy load, some ground) apply to the mouse.",
                         {{"off", "Off"}, {"soft", "Softened (half speed becomes 71%)"}, {"full", "Full (as with a controller)"}}, false, "full",
                         {nullptr, nullptr, nullptr}});
            // (2026-12-04, pull request 4 by Hinaloth, a requested feature: the game has none. Shown only while a gun is
            // out or a bow is drawn; game_fixes.cpp readInputHook, drawn by pcsx2gs (HostStubs.cpp DrawReticle). In the
            // middle of the picture: the contributor checked that shots land there, up close and far off. reticle_offset,
            // on the Debug page, moves it. At the merge (2026-12-05, the user's): off unless the player turns it on, in
            // every preset, and on the Experimental page, since it is not the game as it was made; and, once they had
            // tried it, "(not recommended)" beside its toggle.)
            t.push_back({"reticle", Page::Experimental, "Reticle", "Reticle with ranged weapons (not recommended)",
                         "A small crosshair in the middle of the screen while a gun is out or a bow is drawn; hidden otherwise. "
                         "Shots land where it points.",
                         kOnOff, true, "off", {"off", "off", "off"}});
            // (the contributor's: "a cross, a dot, a circle with a dot", then a look for each weapon: game_fixes.cpp,
            // kReticleWeapons. The order is live().reticleStyle's.)
            t.push_back({"reticle_style", Page::Experimental, "Reticle", "Reticle look", "",
                         {{"auto", "Automatic (by weapon)",
                           "Each weapon its own: a dot for handguns, rifles and bows; an empty circle for the Ingram, the RPK "
                           "and the M3; a cross for the Panzerfaust and the Grenade Launcher; none for the SSG69, which has its "
                           "own scope."},
                          {"cross", "Cross"},
                          {"dot", "Dot"},
                          {"circle", "Circle with a dot"},
                          {"ring", "Empty circle"}},
                         false, "auto", {nullptr, nullptr, nullptr}, false, {}, "reticle"});
            // (the contributor's: a size slider, so it "can be there without being intrusive"; it stays centred)
            t.push_back({"reticle_size", Page::Experimental, "Reticle", "Reticle size", "", {}, false, "100", {nullptr, nullptr, nullptr},
                         false, {25, 300, "%d%%", 100, nullptr, "%d%% (Default)"}, "reticle"});
            // (2026-12-02, the user's: the Bug reports and Testing sections of the Experimental page under a Debug page)
            t.push_back({"record_pictures", Page::Debug, "Bug Reports", "Keep the last few seconds (F1 saves them)",
                         "Saw a glitch? Press F1 right away: the last few seconds of pictures are saved as a catch (the game pauses a "
                         "few seconds).",
                         kOnOff, true, "off", {nullptr, nullptr, nullptr}});
            // (2026-11-27, the user's: the catches had grown to 6.5 GB unnoticed. "a setting for how many F1 snapshots are
            // kept at a time, with a disclaimer about how much space each one takes up, how they can balloon in filesize,
            // and where they're stored")
            t.push_back({"record_keep", Page::Debug, "Bug Reports", "F1 catches kept",
                         "Each catch takes about 250 MB of disk space (512 uncompressed pictures), so they add up quickly: 10 "
                         "catches are 2.5 GB. When a new one is saved, the oldest beyond this number are deleted. They are stored "
                         "in the logs folder next to STAR.exe, as pictures_1, pictures_2, ...",
                         {{"1", "1 (250 MB)"},
                          {"3", "3 (750 MB)"},
                          {"5", "5 (1.25 GB)"},
                          {"10", "10 (2.5 GB)"},
                          {"20", "20 (5 GB)"},
                          {"0", "All (no limit)"}},
                         false, "5", {nullptr, nullptr, nullptr}});
            // (since 2026-12-02 the Debug page is always there: this switch adds the tools' tabs to it)
            t.push_back({"debug_menu", Page::Debug, "Testing", "Debug tools in the F2 menu",
                         "Location teleport (with teleport points of your own), item spawner and creature spawner, as tabs of "
                         "this page in the F2 menu.\n"
                         "Also turns on two developer keys: F8 saves a memory dump (about 32 MB a press) and F10 saves one "
                         "frame's drawing data, both into the program's folder.",
                         kOnOff, true, "off", {nullptr, nullptr, nullptr}, true});
            // (2026-12-04, the contributor's: kept as a debug option "so if anyone has a problem they can adjust it on their
            // end". 0 = the middle, where the contributor found shots land up close and far off.)
            t.push_back({"reticle_offset", Page::Debug, "Testing", "Reticle height",
                         "Moves the reticle up or down, in the game's own pixels (448 from top to bottom; positive is lower), "
                         "for every weapon. It is already where shots land (with a bow a little lower, where its arrows fly true): "
                         "change this only if they do not for you.",
                         {}, false, "0", {nullptr, nullptr, nullptr}, false, {-40, 80, "%d px", 0, nullptr, "%d px (middle)"}});
            return t;
        }

        const Preset kPresets[kPresetCount] = {
            {"original", "Original", "As it was on the PlayStation 2.",
             "The game's own look: 640x448, 30fps, the game's shadows, flicker filter and glow. No changes to how it plays."},
            {"remastered", "Remastered", "The original, sharper and smoother.",
             "3x resolution, FXAA, unlocked framerate, sharp and close-up shadows, no self-shadows (the game's are very "
             "buggy), no flicker filter, reduced input lag, the text fixes and true analog aiming."},
            // (the user's wording, 2026-11-29: the old one "focuses too much on shadows". Their short line ended in
            // "... true widescreen support", five letters more than the launcher's button shows.)
            {"star", "STAR", "Remastered, plus PC controls and true widescreen.",
             "Everything in Remastered, plus rebindable PC controls, proper widescreen support, and adjustable field of "
             "view."},
        };

        std::string lower(std::string text)
        {
            for (char &c : text)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return text;
        }

        std::string trim(const std::string &text)
        {
            const size_t first = text.find_first_not_of(" \t\r\n");
            const size_t last = text.find_last_not_of(" \t\r\n");
            return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
        }
    }

    const Preset kCustom = {"custom", "Custom", "Your own settings.",
                            "Change any option below to make your own set. It is kept while you try another preset: choose Custom "
                            "to go back to it."};

    const char *pageNote(Page page)
    {
        return page == Page::Experimental ? "These settings fundamentally go against the game's intended experience and are "
                                            "recommended for repeat playthroughs."
                                          : nullptr;
    }

    std::string viewText(int degrees, bool wide, bool atMark)
    {
        // (the same sum as game_fixes.cpp, scaleFov: in widescreen the view keeps its height and gains at the sides)
        const double shown = wide ? 2.0 * std::atan(std::tan(degrees * 3.14159265358979 / 360.0) * (448.0 / 360.0)) * 180.0 / 3.14159265358979
                                  : static_cast<double>(degrees);
        return std::to_string(static_cast<int>(shown + 0.5)) + "\xC2\xB0" + (atMark ? (wide ? " (Default)" : " (PS2 Default)") : "");
    }

    const std::vector<Option> &table()
    {
        static const std::vector<Option> options = makeTable();
        return options;
    }

    const Option &option(const char *key)
    {
        for (const Option &one : table())
            if (std::string(one.key) == key)
                return one;
        std::fprintf(stderr, "[STAR] options: no option \"%s\"\n", key);
        std::abort();
    }

    int choiceIndex(const Option &option, const std::string &value)
    {
        for (size_t i = 0; i < option.choices.size(); ++i)
            if (value == option.choices[i].value)
                return static_cast<int>(i);
        return -1;
    }

    int crtLook(const std::string &name)
    {
        static const struct
        {
            const char *name;
            int look;
        } kLooks[] = {{"tv", 1}, {"scanlines", 3}, {"trinitron", 4}, {"jvc", 5}, {"pvm", 6}, {"ikegami", 7}}; // (2: was Monitor)
        for (const auto &one : kLooks)
            if (name == one.name)
                return one.look;
        return 0;
    }

    static bool hasSubTabs(Page page)
    {
        return page == Page::Graphics || page == Page::Debug;
    }

    std::string subTab(const Option &one)
    {
        if (!hasSubTabs(one.page))
            return {};
        const std::string section = one.section;
        return section.substr(0, section.find('/'));
    }

    std::string heading(const Option &one)
    {
        const std::string section = one.section;
        if (!hasSubTabs(one.page))
            return section;
        const size_t slash = section.find('/');
        return slash == std::string::npos ? std::string() : section.substr(slash + 1);
    }

    std::vector<std::string> subTabs(Page page)
    {
        std::vector<std::string> tabs;
        for (const Option &one : table())
            if (one.page == page)
                if (const std::string tab = subTab(one); !tab.empty() && std::find(tabs.begin(), tabs.end(), tab) == tabs.end())
                    tabs.push_back(tab);
        return tabs;
    }

    const char *choiceLabel(const Option &option, const std::string &value)
    {
        const int index = choiceIndex(option, value);
        return index >= 0 ? option.choices[static_cast<size_t>(index)].label : "";
    }

    const Preset &preset(int index) { return kPresets[std::clamp(index, 0, kPresetCount - 1)]; }

    bool matchesPreset(int index, const Values &values)
    {
        if (index < 0 || index >= kPresetCount)
            return false;
        for (const Option &one : table())
            if (one.presets[index])
            {
                const auto found = values.find(one.key);
                if (found == values.end() || found->second != one.presets[index])
                    return false;
            }
        return true;
    }

    int presetOf(const Values &values)
    {
        for (int p = 0; p < kPresetCount; ++p)
            if (matchesPreset(p, values))
                return p;
        return -1;
    }

    const char *presetId(int index) { return index >= 0 && index < kPresetCount ? kPresets[index].id : kCustom.id; }

    int chosenPreset(const Values &fromFile, const Values &values)
    {
        if (const auto saved = fromFile.find("preset"); saved != fromFile.end())
        {
            if (saved->second == kCustom.id)
                return -1;
            for (int p = 0; p < kPresetCount; ++p)
                if (saved->second == kPresets[p].id && matchesPreset(p, values))
                    return p;
        }
        return presetOf(values);
    }

    void applyPreset(int index, Values &values)
    {
        if (index < 0 || index >= kPresetCount)
            return;
        for (const Option &one : table())
            if (one.presets[index])
                values[one.key] = one.presets[index];
    }

    std::string encodeCustom(const Values &values)
    {
        std::string line;
        for (const Option &one : table())
            if (one.presets[0])
                if (const auto found = values.find(one.key); found != values.end())
                    line += (line.empty() ? "" : " ") + std::string(one.key) + ":" + found->second;
        return line;
    }

    Values decodeCustom(const std::string &line)
    {
        Values values;
        std::istringstream in(line);
        std::string pair;
        while (in >> pair)
        {
            const size_t colon = pair.find(':');
            if (colon == std::string::npos || colon == 0 || colon + 1 >= pair.size())
                continue;
            const std::string key = lower(pair.substr(0, colon));
            for (const Option &one : table())
                if (one.presets[0] && key == one.key)
                    values[key] = lower(pair.substr(colon + 1));
        }
        return values;
    }

    Values readFile(const std::filesystem::path &file)
    {
        Values values;
        std::ifstream in(file);
        std::string line;
        while (std::getline(in, line))
        {
            if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF && static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF)
                line.erase(0, 3); // a UTF-8 byte order mark (Notepad)
            const size_t start = line.find_first_not_of(" \t");
            if (start == std::string::npos || line[start] == '#' || line[start] == ';')
                continue;
            const size_t equals = line.find('=');
            if (equals == std::string::npos)
                continue;
            std::string value = line.substr(equals + 1);
            // a note after the value ('#' or ';'), except in the disc image's path, where both can be part of a name
            // (and in a controller's name, star/pad_map.h: kept as written too, since the runtime looks for that name)
            const std::string name = lower(trim(line.substr(0, equals)));
            const bool asWritten = name == "disc_image" || name == "joy_device";
            if (!asWritten)
                if (const size_t note = value.find_first_of("#;"); note != std::string::npos)
                    value.erase(note);
            values[name] = asWritten ? trim(value) : lower(trim(value));
        }
        return values;
    }

    bool writeFile(const std::filesystem::path &file, const std::vector<std::pair<std::string, std::string>> &values)
    {
        std::vector<std::string> lines;
        {
            std::ifstream in(file);
            std::string line;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                lines.push_back(line);
            }
        }
        std::vector<bool> written(values.size(), false);
        for (std::string &line : lines)
        {
            const size_t start = line.find_first_not_of(" \t");
            if (start == std::string::npos || line[start] == '#' || line[start] == ';')
                continue;
            const size_t equals = line.find('=');
            if (equals == std::string::npos)
                continue;
            const std::string name = lower(trim(line.substr(start, equals - start)));
            for (size_t i = 0; i < values.size(); ++i)
                if (name == values[i].first)
                {
                    line = values[i].first + " = " + values[i].second;
                    written[i] = true;
                }
        }
        for (size_t i = 0; i < values.size(); ++i)
            if (!written[i])
                lines.push_back(values[i].first + " = " + values[i].second);
        std::ofstream out(file, std::ios::trunc);
        for (const std::string &line : lines)
            out << line << "\n";
        return out.good();
    }

    Values withFallbacks(const Values &fromFile)
    {
        // The preset the file names, and whether the file has any setting at all. Two cases take a preset's values as
        // they are NOW instead of the file's lines:
        //   - nothing in the file (or no file): a fresh start, on STAR;
        //   - a file from before 0.9.2 (it has no widescreen line) that names a preset. Until then the launcher wrote
        //     "custom" as soon as a value left its preset, so a named preset means the values were that preset's;
        //     the player chose the preset, and gets what it is today (0.9.2: Remastered without self-shadows, STAR
        //     with widescreen). A file of the player's own settings keeps every line, and widescreen, which it does
        //     not have, is off.
        int named = -1;
        if (const auto saved = fromFile.find("preset"); saved != fromFile.end())
            for (int p = 0; p < kPresetCount; ++p)
                if (saved->second == kPresets[p].id)
                    named = p;
        bool any = false;
        for (const Option &one : table())
            if (const auto found = fromFile.find(one.key); found != fromFile.end() && !found->second.empty())
                any = true;
        if (!any)
            named = kPresetCount - 1;
        const bool preset = named >= 0 && (!any || fromFile.find("widescreen") == fromFile.end());
        Values values;
        for (const Option &one : table())
        {
            const auto found = fromFile.find(one.key);
            std::string value = found != fromFile.end() && !found->second.empty() ? found->second : std::string(one.fallback);
            // (2026-12-04) an option newer than the file (no line: reticle, for a file of 0.9.3) takes the value of the
            // preset the file names, so the preset still holds; a file of the player's own takes the program's own
            const bool missing = found == fromFile.end() || found->second.empty();
            if (missing && named >= 0 && one.presets[named])
                value = one.presets[named];
            if (preset && one.presets[named])
                value = one.presets[named];
            // the other spellings the program reads (main.cpp loadSettings), for every on / off option (a switch, or
            // Framerate's two choices)
            const bool onOff = one.toggle || (one.choices.size() == 2 && std::string(one.choices[0].value) == "off" &&
                                              std::string(one.choices[1].value) == "on");
            if (onOff && (value == "yes" || value == "1" || value == "true"))
                value = "on";
            else if (onOff && (value == "no" || value == "0" || value == "false"))
                value = "off";
            else if (std::string(one.key) == "self_shadows" && value == "clean")
                value = "off"; // (lit side only, taken out on 2026-11-25: read as off)
            values[one.key] = value;
        }
        return values;
    }
}
