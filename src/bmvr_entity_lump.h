#pragma once
// Walks a BSP entity lump ({ "key" "value" ... } blocks). Plain C++, no
// engine calls: tested natively against the game's maps.
#include <cstddef>
#include <string>

namespace bmvr::entlump
{
    // One entity's keys as views into the lump (not NUL-terminated).
    struct Key
    {
        const char* key = nullptr;
        size_t keyLen = 0;
        const char* value = nullptr;
        size_t valueLen = 0;
    };

    inline bool KeyIs(const Key& k, const char* name)
    {
        size_t i = 0;
        for (; i < k.keyLen && name[i]; ++i)
        {
            char c = k.key[i];
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
            if (c != name[i])
                return false;
        }
        return i == k.keyLen && name[i] == 0;
    }

    inline std::string Value(const Key& k) { return std::string(k.value, k.valueLen); }

    // Calls onEntity(const Key* keys, int count) for every block. Keys past
    // 64 in one block are dropped. Stops at a malformed block.
    template <typename F> int ForEachEntity(const char* lump, size_t len, F onEntity)
    {
        Key keys[64];
        int entities = 0;
        size_t p = 0;
        auto skipSpace = [&]() {
            while (p < len && (lump[p] == ' ' || lump[p] == '\t' || lump[p] == '\r' || lump[p] == '\n'))
                ++p;
        };
        auto quoted = [&](const char*& s, size_t& n) {
            skipSpace();
            if (p >= len || lump[p] != '"')
                return false;
            const size_t start = ++p;
            while (p < len && lump[p] != '"')
                ++p;
            if (p >= len)
                return false;
            s = lump + start;
            n = p - start;
            ++p;
            return true;
        };
        while (true)
        {
            skipSpace();
            if (p >= len || lump[p] != '{')
                break;
            ++p;
            int count = 0;
            bool closed = false;
            while (true)
            {
                skipSpace();
                if (p < len && lump[p] == '}')
                {
                    ++p;
                    closed = true;
                    break;
                }
                Key k;
                if (!quoted(k.key, k.keyLen) || !quoted(k.value, k.valueLen))
                    break;
                if (count < 64)
                    keys[count++] = k;
            }
            if (!closed)
                break;
            onEntity(static_cast<const Key*>(keys), count);
            ++entities;
        }
        return entities;
    }
}
