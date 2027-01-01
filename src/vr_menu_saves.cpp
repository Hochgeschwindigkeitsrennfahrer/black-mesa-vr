// Load Game with hundreds of saves (user 2026-12-28, 433 of them): the page makes a card per save at once and the UI draws
// every one of them each frame, off the page too, each with its own screenshot and two blur passes: 105 -> 65 fps and a
// second of standstill at opening. The page's own text is changed as the game reads it; nothing on disk is touched. The
// length stays the same (the room comes out of a comment), so nobody has to be told another file size.
#include "bmvr_prof.h"
#include "vr_menu_saves.h"
#include "game.h"
#include <windows.h>
#include <atomic>
#include <cstring>
#include <string>

namespace bmvr
{
    MenuFileReadFn g_OrigMenuFileRead = nullptr;

    namespace
    {
        struct Edit { const char* from; const char* to; };
        struct Page
        {
            const char* name;
            const char* mark;      // only this file has it
            const char* comment;   // gives up the room for the edits
            Edit edits[6];
        };

        const Page kPages[] =
        {
            { "carousel", "Item { id: carousel\n",
                "// The cards are laid out by a Repeater rather than a ListView: a ListView destroys and\n"
                "// recreates delegates that scroll far out of view, and recreated cards are unknown to\n"
                "// the navigation (no hover selection, stale keyboard selection).\n",
                // Opacity, not visible: a Row closes up over invisible cards. One page of room on both sides.
                { { "item.carousel = carousel;",
                    "item.opacity = Qt.binding(function () { return index < leftIndex - visibleCount"
                    " || index >= leftIndex + 2 * visibleCount ? 0 : 1; }); item.carousel = carousel;" }, {} } },
            { "card", "Item { id: carouselItem\n",
                "// Save type pill (Load / Save Game only). Built only when there is a label: New\n"
                "        // Game's chapter cards would otherwise each create a blur they never show.\n",
                { { "property Item carousel: null\n", "property Item carousel: null; property bool near: carousel !== null && opacity > 0\n" },
                  { "source: carouselItem.thumbnailUrl\n", "source: near ? carouselItem.thumbnailUrl : \"\"\n" },
                  { "active: carouselItem.captionLabel.length > 0", "active: near && carouselItem.captionLabel.length > 0" },
                  // Laying out the titles was a third of the time a card takes to make.
                  { "undefined\n            text: carouselItem.chapterName\n", "undefined\n            text: near ? carouselItem.chapterName : \"\"\n" },
                  { "width: parent.width\n                    text: carouselItem.chapterName\n",
                    "width: parent.width\n                    text: near ? carouselItem.chapterName : \"\"\n" },
                  { "text: carouselItem.subtitle\n", "text: near ? carouselItem.subtitle : \"\"\n" } } },
            // The list of saves, made at every opening of the menu too: two dates per comparison, thousands of them.
            { "save list", "function getSaveGames() {\n",
                "// maps/<map>.txt, the multiplayer loading screen info: \n"
                "    // a name, the recommended players, and Images / Descriptions keyed by info_observer_menu id.\n"
                "    // Image paths are relative to materials/vgui, without the aspect ratio suffix.\n"
                "    // Returns { name, players, images: [{ key, path }], descriptions: [{ key, text }] }.\n",
                { { ".sort(function (a, b) {\n                return new Date(b.dateCreated) - new Date(a.dateCreated);\n            }).map(function (save) {\n",
                    ".map(function (e) { return { e: e, t: +new Date(e.dateCreated) }; }).sort(function (a, b) {\n"
                    "                return b.t - a.t;\n            }).map(function (d) {\n                var save = d.e;\n" } } },
        };

        bool ReplaceOnce(std::string& text, const char* from, const std::string& to)
        {
            const size_t at = text.find(from);
            if (at == std::string::npos || text.find(from, at + 1) != std::string::npos)
                return false;
            text.replace(at, std::strlen(from), to);
            return true;
        }

        // false: the page is not the one this was written for; text is then not to be used.
        bool PatchPage(const Page& page, std::string& text)
        {
            const size_t length = text.size();
            for (const Edit& e : page.edits)
                if (e.from && !ReplaceOnce(text, e.from, e.to))
                    return false;
            const size_t grown = text.size() - length, room = std::strlen(page.comment);
            if (room < grown + 3)
                return false;
            return ReplaceOnce(text, page.comment, "//" + std::string(room - grown - 3, ' ') + "\n") && text.size() == length;
        }

        void PatchMenuFile(char* data, size_t size)
        {
            std::string text(data, size);
            for (const Page& page : kPages)
            {
                if (text.find(page.mark) == std::string::npos)
                    continue;
                const bool ok = PatchPage(page, text);
                if (ok)
                    std::memcpy(data, text.data(), size);
                static std::atomic<int> s_log{ 0 };
                if (s_log++ < 9)
                    Game::logMsg("Menu saves: %s page %s (%u bytes)", page.name,
                        ok ? "changed (only cards near the visible ones, dates once)" : "is not the known one, left as it is",
                        static_cast<unsigned>(size));
                return;
            }
        }
    }

    void* MenuFileReadTarget(void* fileSystem)
    {
        return fileSystem ? (*static_cast<void***>(fileSystem))[0] : nullptr;
    }

    int __fastcall MenuFileRead(void* ecx, void* edx, void* out, int size, void* file)
    {
        BMVR_PROF("hook MenuFileRead");
        (void)edx;
        const int got = g_OrigMenuFileRead(ecx, out, size, file);
        // Every file read of the game comes through here: size and first word sort out all but the menu's pages.
        if (got > 4096 && got < 131072
            && (std::memcmp(out, "import QtQuick", 14) == 0 || std::memcmp(out, "pragma Singleton", 16) == 0))
            PatchMenuFile(static_cast<char*>(out), static_cast<size_t>(got));
        return got;
    }
}
