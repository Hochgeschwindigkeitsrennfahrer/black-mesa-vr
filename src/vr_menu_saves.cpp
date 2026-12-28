// Load Game with hundreds of saves (user 2026-12-28, 433 of them): the page makes a card per save at once and the UI draws
// every one of them each frame, off the page too, each with its own screenshot and two blur passes: 105 -> 65 fps and a
// second of standstill at opening. The page's own text is changed as the game reads it; nothing on disk is touched. The
// length stays the same (the room comes out of a comment), so nobody has to be told another file size.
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
            Edit edits[2];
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
                { { "source: carouselItem.thumbnailUrl\n",
                    "source: carouselItem.carousel && carouselItem.opacity > 0 ? carouselItem.thumbnailUrl : \"\"\n" },
                  { "active: carouselItem.captionLabel.length > 0",
                    "active: carouselItem.carousel !== null && carouselItem.opacity > 0 && carouselItem.captionLabel.length > 0" } } },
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
                if (s_log++ < 6)
                    Game::logMsg("Menu saves: %s page %s (%u bytes)", page.name,
                        ok ? "draws only the cards near the visible ones" : "is not the known one, left as it is",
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
        (void)edx;
        const int got = g_OrigMenuFileRead(ecx, out, size, file);
        // Every file read of the game comes through here: size and first word sort out all but the menu's pages.
        if (got > 4096 && got < 65536 && std::memcmp(out, "import QtQuick", 14) == 0)
            PatchMenuFile(static_cast<char*>(out), static_cast<size_t>(got));
        return got;
    }
}
