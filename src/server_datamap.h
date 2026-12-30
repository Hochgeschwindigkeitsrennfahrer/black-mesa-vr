#pragma once
// Server entity datamaps (single player: server.dll is in this process).
// Fields of the game's classes are found by name, so a game update that
// moves them needs no new offsets; a missing field reads -1 (feature off).
#include "offsets.h"
#include "bmvr_seh.h"
#include <cstring>

namespace ServerDataMap
{
    // The game's own CBaseEntity::SetCollisionGroup (vr_carry.cpp); false when
    // this game build's function was not recognised.
    bool SetServerCollisionGroup(void* ent, int group);

    // typedescription_t fieldType values used by the mod.
    constexpr int kFieldFloat = 1, kFieldVector = 3, kFieldInteger = 5, kFieldBoolean = 6, kFieldEmbedded = 10,
        kFieldCustom = 11, kFieldEHandle = 13, kFieldPositionVector = 15, kFieldString = 2, kFieldFunction = 21,
        kFieldCharacter = 8;

    inline void* Vfn(void* ent, int off) { return *reinterpret_cast<void**>(*reinterpret_cast<char**>(ent) + off); }

    // GetDataDescMap through vtable +0x34, only when that slot is the
    // one-instruction getter (offsets.h).
    inline const void* DataMapOf(void* ent)
    {
        const void* map = nullptr;
        BMVR_TRY
        {
            const unsigned char* fn = static_cast<const unsigned char*>(Vfn(ent, Offsets::kServerEntity_GetDataDescMapVtOff));
            if (fn && fn[0] == 0xB8 && fn[5] == 0xC3)   // null: an entity just removed (an item picked up)
                map = *reinterpret_cast<const void* const*>(fn + 1);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { map = nullptr; }
        return map;
    }

    // A field of an entity, guarded; off <= 0 (a field not found) reads nothing.
    template <typename T>
    bool ReadAt(const void* base, int off, T& out)
    {
        if (!base || off <= 0)
            return false;
        bool ok = false;
        BMVR_TRY
        {
            std::memcpy(static_cast<void*>(&out), static_cast<const char*>(base) + off, sizeof(T));
            ok = true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // Write one, guarded; off <= 0 writes nothing.
    template <typename T>
    bool WriteAt(void* base, int off, const T& v)
    {
        if (!base || off <= 0)
            return false;
        bool ok = false;
        BMVR_TRY
        {
            std::memcpy(static_cast<char*>(base) + off, &v, sizeof(T));
            ok = true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    inline const char* DataMapClass(const void* map)
    {
        const char* n = nullptr;
        BMVR_TRY { n = *reinterpret_cast<const char* const*>(static_cast<const char*>(map) + 8); }
        __except (EXCEPTION_EXECUTE_HANDLER) { n = nullptr; }
        return n;
    }

    // The datamap's class or one of its bases (datamap_t base at +12) is named cls.
    inline bool DataMapChainHas(const void* map, const char* cls)
    {
        bool found = false;
        BMVR_TRY
        {
            const char* m = static_cast<const char*>(map);
            for (int depth = 0; m && depth < 32 && !found; ++depth)
            {
                const char* n = *reinterpret_cast<const char* const*>(m + 8);
                found = n && std::strcmp(n, cls) == 0;
                m = *reinterpret_cast<const char* const*>(m + 12);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { found = false; }
        return found;
    }

    // datamap_t { typedescription_t* desc; int num; const char* cls; datamap_t* base; ... }
    inline int FindField(const void* map, const char* name, int type)
    {
        int found = -1;
        BMVR_TRY
        {
            for (int depth = 0; map && depth < 16 && found < 0; ++depth)
            {
                const char* desc = *reinterpret_cast<const char* const*>(map);
                const int num = *reinterpret_cast<const int*>(static_cast<const char*>(map) + 4);
                for (int i = 0; desc && i < num && i < 512; ++i)
                {
                    const char* td = desc + i * Offsets::kServerTypeDescriptionSize;
                    const char* fn = *reinterpret_cast<const char* const*>(td + 4);
                    if (fn && std::strcmp(fn, name) == 0 && *reinterpret_cast<const int*>(td) == type)
                    {
                        found = *reinterpret_cast<const int*>(td + 8);
                        break;
                    }
                }
                map = *reinterpret_cast<const void* const*>(static_cast<const char*>(map) + 12);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { found = -1; }
        return found;
    }

    // An embedded field (FIELD_EMBEDDED): its offset and its own datamap
    // (typedescription_t +0x20).
    inline int FindEmbedded(const void* map, const char* name, const void*& inner)
    {
        int found = -1;
        inner = nullptr;
        BMVR_TRY
        {
            for (int depth = 0; map && depth < 16 && found < 0; ++depth)
            {
                const char* desc = *reinterpret_cast<const char* const*>(map);
                const int num = *reinterpret_cast<const int*>(static_cast<const char*>(map) + 4);
                for (int i = 0; desc && i < num && i < 512; ++i)
                {
                    const char* td = desc + i * Offsets::kServerTypeDescriptionSize;
                    const char* fn = *reinterpret_cast<const char* const*>(td + 4);
                    if (fn && std::strcmp(fn, name) == 0 && *reinterpret_cast<const int*>(td) == kFieldEmbedded)
                    {
                        found = *reinterpret_cast<const int*>(td + 8);
                        inner = *reinterpret_cast<const void* const*>(td + 0x20);
                        break;
                    }
                }
                map = *reinterpret_cast<const void* const*>(static_cast<const char*>(map) + 12);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { found = -1; inner = nullptr; }
        return found;
    }

    // m_Collision's m_vecMins / m_vecMaxs as offsets in the entity; left alone when the datamap has none.
    inline void FindCollisionBounds(const void* map, int& mins, int& maxs)
    {
        const void* coll = nullptr;
        const int base = FindEmbedded(map, "m_Collision", coll);
        const char* cls = coll ? DataMapClass(coll) : nullptr;
        bool isColl = false;
        BMVR_TRY { isColl = cls && std::strcmp(cls, "CCollisionProperty") == 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) { isColl = false; }
        const int mn = isColl ? FindField(coll, "m_vecMins", kFieldVector) : -1;
        const int mx = isColl ? FindField(coll, "m_vecMaxs", kFieldVector) : -1;
        if (base > 0 && mn >= 0 && mx >= 0)
        {
            mins = base + mn;
            maxs = base + mx;
        }
    }

}
