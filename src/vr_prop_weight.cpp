#include "vr_prop_weight.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace PropWeight
{
    using namespace FingerFit;

    namespace
    {
        // Black Mesa's props have the default of 1 kg, or odd ones (a taco of 30 kg, a wrench of 20). First match in the
        // model's file name. hands: 0 = by weight and size, 1 = one is enough (a handle, a rim, a stand), 2 = both.
        struct Row { const char* name; float kg; int hands; };
        const Row kTable[] = {
            // weapons and their ammo (the game's MP5 is 20 kg)
            { "w_mp5grenade", .3f, 1 }, { "w_mp5", 3.f, 1 }, { "w_shotgun", 3.6f, 1 }, { "w_357ammobox", .5f, 1 }, { "w_357", 1.4f, 1 }, { "w_glock", 1.f, 1 },
            { "w_crossbow_clip", .4f, 1 }, { "w_crossbow", 4.f, 1 }, { "w_rpgammo", 3.f, 1 }, { "w_rpg_projectile", 3.f, 1 }, { "w_rpg", 7.f, 1 },
            { "w_gaussammo", 2.f, 1 }, { "w_gauss", 9.f, 1 }, { "w_egon", 11.f, 1 }, { "w_hgun", 5.f, 1 },
            // names that hold another row's name
            { "mopbucket", 6.f, 1 }, { "chemjar", 1.5f, 1 }, { "ivstand_bag", .6f, 1 }, { "hevplate", 3.f, 1 }, { "portablebattery", 14.f, 0 }, { "cardboardbox01", 1.6f, 1 },
            { "calhoun_book", .8f, 1 }, { "life_preserver", 3.f, 1 },
            // drink and food
            { "drinkcan", .35f, 1 }, { "popcan", .35f, 1 }, { "metalcan", .3f, 1 }, { "coffeemug", .35f, 1 }, { "styrofoam", .05f, 1 },
            { "plasticbottle", .6f, 1 }, { "glassbottle", .7f, 1 }, { "milkcarton", 1.f, 1 }, { "takeout", .4f, 1 }, { "taco", .2f, 1 },
            { "donutbox", .5f, 1 }, { "donut", .08f, 1 }, { "pizza", .7f, 1 }, { "food_tray", .5f, 1 }, { "plate", .6f, 1 }, { "spork", .02f, 1 },
            { "vm_snack", .15f, 1 }, { "coffe_pot", 1.2f, 1 }, { "coffee_pot", 1.2f, 1 }, { "metalpot", 2.f, 1 }, { "pot02", 1.5f, 1 }, { "watermelon", 5.f, 1 },
            { "microwave", 11.f, 0 }, { "mixer", 9.f, 0 },
            // office
            { "paperfolder", .8f, 1 }, { "folder", .3f, 1 }, { "binder", .8f, 1 }, { "notepad", .25f, 1 }, { "clipboard", .3f, 1 }, { "book_", .8f, 1 },
            { "book0", .8f, 1 }, { "books_", 4.f, 1 }, { "wideognomes", .5f, 1 }, { "paper_box", 7.f, 0 }, { "woodpaperfile", 2.f, 1 }, { "file_box_bottom", 1.f, 1 }, { "computer_keyboard", .9f, 1 },
            { "bim_keyboard", .9f, 1 }, { "computer01_keyboard", .9f, 1 }, { "computer_mouse", .12f, 1 }, { "stapler", .3f, 1 }, { "holepunch", .5f, 1 }, { "scissors", .15f, 1 }, { "newspaper", .3f, 1 }, { "chumplush", .8f, 1 }, { "mugmat", .05f, 1 }, { "office_phone", 1.2f, 1 }, { "calculator", .15f, 1 }, { "pencil", .02f, 1 },
            { "nameplaque", .4f, 1 }, { "computer_monitor04", 8.f, 2 }, { "computer_monitor", 13.f, 0 }, { "macmonitor", 11.f, 0 }, { "monitor01b", 11.f, 2 }, { "bim_screen", 11.f, 0 },
            { "computer_desktop", 9.f, 2 }, { "bim_processor", 9.f, 2 }, { "open_laptop", 2.5f, 1 }, { "cd_drive", .9f, 1 }, { "vcr", 4.f, 1 }, { "videocassettes", 1.f, 1 }, { "videocassette", .25f, 1 },
            { "tv_small", 13.f, 2 }, { "desklamp", 1.8f, 1 }, { "lamp_floor", 6.f, 1 }, { "pictureframe01", .4f, 1 }, { "pictureframe", 2.f, 1 },
            { "office_chair", 12.f, 2 }, { "chair_office", 12.f, 2 }, { "stackingchair", 4.5f, 1 }, { "lab_stool", 6.f, 1 }, { "chair", 6.f, 1 },
            { "metalbin", 2.5f, 1 }, { "canteenbin", 7.f, 0 }, { "trashbin", 9.f, 0 }, { "plant_office", 14.f, 2 }, { "partition_", 16.f, 2 }, { "furniture_table", 17.f, 2 },
            // boxes
            { "cardboard_box", 5.f, 0 }, { "cardboard_48", 9.f, 2 }, { "cardboard_64", 9.f, 2 }, { "cardboard_32", 6.f, 2 }, { "cardboard_open", 5.f, 2 },
            { "plasticcrate", 2.5f, 1 }, { "plasticbasket", 1.f, 1 }, { "box01a", .4f, 1 }, { "bogroll", .15f, 1 },
            { "missile_crate_lid", 7.f, 0 }, { "missile_crate", 24.f, 2 }, { "storagetrunk", 14.f, 2 }, { "hardcase", 4.f, 1 }, { "ammobox", 9.f, 1 },
            { "smalltoolbox", 7.f, 1 }, { "supplycrate01a_lid", 5.f, 0 }, { "securitycrate01a_lid", 5.f, 0 }, { "supplycrate", 8.f, 1 } /* carried and thrown with one hand (user 2026-12-25) */, { "securitycrate", 16.f, 2 },
            // barrels, tanks, cans
            { "rumpled", 16.f, 2 }, { "barrel01_explosive", 26.f, 2 }, { "oildrum001_explosive", 26.f, 2 }, { "int_barrel", 20.f, 2 }, { "barrel", 18.f, 2 }, { "oildrum", 18.f, 2 },
            { "nitrogentank_xl", 34.f, 2 }, { "nitrogentank", 24.f, 2 }, { "chloride_tank", 20.f, 2 }, { "gascanister", 11.f, 1 }, { "petrolcan", 7.f, 1 }, { "gascan", 7.f, 1 },
            { "metal_paintcan", 5.f, 1 }, { "metalcontainer01", 6.f, 1 }, { "metalcontainer03", 6.f, 1 }, { "metalcontainer", .8f, 1 }, { "plasticcontainer", .7f, 1 },
            { "extinguisher", 7.f, 1 }, { "oil_engine", 4.f, 1 }, { "plasticbucket", 1.2f, 1 }, { "metalbucket02", 5.f, 1 }, { "bucket", 1.5f, 1 }, { "wheelbarrow", 14.f, 2 },
            // lab and medical
            { "beaker", .25f, 1 }, { "petridish", .04f, 1 }, { "jar0", .5f, 1 }, { "vacuumflask", .8f, 1 }, { "tuberack", .5f, 1 }, { "substance_tray", 2.f, 1 }, { "substancetray", 2.f, 1 },
            { "specimencontainer01b_lid", .5f, 1 }, { "specimencontainer", 4.f, 1 }, { "microscope", 4.5f, 1 }, { "sterilizer", 14.f, 2 }, { "ivstand", 5.f, 1 }, { "bonesaw", .6f, 1 },
            { "scalpel", .04f, 1 }, { "autopsy_hammer", .8f, 1 }, { "handtowel", .4f, 1 }, { "towel", .5f, 1 }, { "soap_dish", .1f, 1 }, { "soap", .15f, 1 }, { "battery_empty", 1.2f, 1 }, { "car_battery", 11.f, 1 },
            { "6vbattery", .9f, 1 }, { "battery", .1f, 1 }, { "capacitor", .1f, 1 },
            // tools
            { "flare", .25f, 1 }, { "screwdriver", .2f, 1 }, { "wrench", 1.2f, 1 }, { "spanner", .7f, 1 }, { "pliers", .5f, 1 }, { "hacksaw", .7f, 1 }, { "soldering", .3f, 1 }, { "ripcutters", 2.5f, 1 },
            { "drill", 2.f, 1 }, { "shovel", 2.f, 1 }, { "plunger", .6f, 1 }, { "gluegun", .4f, 1 }, { "aircan", .5f, 1 }, { "oil_can", .8f, 1 }, { "shoe001", .6f, 1 }, { "smoking_boots", 1.2f, 1 }, { "mop0", 1.5f, 1 }, { "caulktube", .4f, 1 }, { "duct_tape", .3f, 1 }, { "padlock", .5f, 1 }, { "wd43", .45f, 1 },
            { "cable_reel", 11.f, 0 }, { "wirespool01a", 5.f, 1 }, { "flashlight", .5f, 1 }, { "walkietalkie", .6f, 1 }, { "goggles", .2f, 1 }, { "earmuffs", .25f, 1 }, { "welding_mask", .6f, 1 },
            { "dust_mask", .05f, 1 }, { "hardhat", .4f, 1 }, { "hev_mark3_helmet", 2.f, 1 }, { "helmet", 1.3f, 1 }, { "guard_vest", 5.f, 1 }, { "c4_", 1.5f, 1 }, { "valvewheel", 7.f, 1 },
            { "grapple_gun", 5.f, 1 }, { "grapple_hook", 2.f, 1 }, { "crane_hook", 14.f, 0 }, { "carcass_hook", 4.f, 1 }, { "handtruck", 11.f, 2 }, { "ladder", 9.f, 2 }, { "tire001b_truck", 25.f, 2 }, { "truck_tire", 25.f, 2 }, { "tire", 9.f, 1 },
            // outside, signs, building
            { "cone_stack", 9.f, 2 }, { "cone", 3.f, 1 }, { "wetfloorsign", 1.5f, 1 }, { "roadsign", 3.f, 1 }, { "signpanel", 2.5f, 1 }, { "barricade", 17.f, 2 }, { "light_floodlight", 9.f, 1 },
            { "survey_tripod", 5.f, 1 }, { "dopplerscanner", 3.f, 1 }, { "cinderblock", 15.f, 2 }, { "breezeblock", 10.f, 1 }, { "concrete_bag", 25.f, 2 }, { "wood_board06", 8.f, 1 }, { "wood_board04", 4.5f, 1 },
            { "wood_board", 2.5f, 1 }, { "bench", 14.f, 2 }, { "cattle_skull", 5.f, 1 }, { "lantern", .9f, 1 },
            // radios
            { "prc77", 7.f, 1 }, { "army_radio", 22.f, 2 }, { "reciever_cart", 90.f, 2 } /* over the limit: stays */, { "reciever", 7.f, 1 }, { "receiver", 7.f, 1 },
            // the ground turret, 50 kg in the game
            { "sentry_ground", 16.f, 2 },
            // dead ones: 15 kg in the game and a wide box with the legs out, which made it a thing for both hands (user 2026-12-28)
            { "headcrab", 5.f, 1 }, { "bebcrab", 1.5f, 1 },
            // Vortigaunts
            { "vort_pot", 6.f, 1 }, { "vort_vase01", 6.f, 1 }, { "vort_vase", 20.f, 2 },
        };
        const char* const kPieces[] = { "gib", "chunk", "_break", "_p1", "_p2", "_p3", "_p4", "shard", "drawer_" };

        V3 Capped(const V3& v, float most)
        {
            const float l = Len(v);
            return l > most ? v * (most / l) : v;
        }
        void Square(M34& m)   // rounding errors out of the turn
        {
            const V3 x = Unit({ m.m[0][0], m.m[1][0], m.m[2][0] }), z = Unit(Cross(x, { m.m[0][1], m.m[1][1], m.m[2][1] })), y = Cross(z, x);
            const V3 c[3] = { x, y, z };
            for (int i = 0; i < 3; ++i)
            {
                m.m[0][i] = c[i].x;
                m.m[1][i] = c[i].y;
                m.m[2][i] = c[i].z;
            }
        }
        M34 At(const M34& turn, const V3& p)
        {
            M34 o = turn;
            o.m[0][3] = p.x;
            o.m[1][3] = p.y;
            o.m[2][3] = p.z;
            return o;
        }
    }

    M34 Turned(const M34& m, const V3& w)
    {
        const float a = Len(w);
        if (a < 1e-7f)
            return m;
        const V3 k = w * (1.f / a);
        const float c = std::cos(a), s = std::sin(a);
        M34 o = m;
        for (int i = 0; i < 3; ++i)
        {
            const V3 v{ m.m[0][i], m.m[1][i], m.m[2][i] };
            const V3 r = v * c + Cross(k, v) * s + k * (Dot(k, v) * (1.f - c));
            o.m[0][i] = r.x;
            o.m[1][i] = r.y;
            o.m[2][i] = r.z;
        }
        return o;
    }
    V3 TurnBetween(const M34& a, const M34& b)
    {
        V3 s;
        float tr = 0.f;
        for (int i = 0; i < 3; ++i)
        {
            const V3 u{ a.m[0][i], a.m[1][i], a.m[2][i] }, v{ b.m[0][i], b.m[1][i], b.m[2][i] };
            s = s + Cross(u, v);
            tr += Dot(u, v);
        }
        const float sn = Len(s) * 0.5f, cs = (tr - 1.f) * 0.5f, ang = std::atan2(sn, cs);
        return sn > 1e-6f ? s * (ang / (2.f * sn)) : V3{};
    }

    M34 Inverse(const M34& m) { return FingerFit::Hand::Inverse(m); }

    What Of(const char* model, float declaredKg, const V3& size)
    {
        char name[96]{};
        const char* at = model ? model : "";
        for (const char* p = at; *p; ++p)
            if (*p == '/' || *p == '\\')
                at = p + 1;
        for (size_t i = 0; at[i] && i + 1 < sizeof(name); ++i)
            name[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(at[i])));
        What w;
        const float litres = std::max(size.x * size.y * size.z, 0.f) * 0.016387f;   // of its box
        bool piece = false;
        for (const char* p : kPieces)
            piece = piece || std::strstr(name, p) || (model && std::strstr(model, "gibs/"));
        int hands = 0;
        for (const Row& r : kTable)
            if (!w.named && (!piece || r.kg < 1.f) && std::strstr(name, r.name))
            {
                w.named = true;
                w.kg = r.kg;
                hands = r.hands;
            }
        const float byBox = std::clamp(0.08f * litres + 0.1f, 0.1f, 25.f);
        if (piece && !w.named)
        {
            w.kg = std::min(declaredKg > 1.001f ? declaredKg : 1e9f, 0.02f * litres + 0.5f);
            hands = w.kg < 12.f ? 1 : 0;
        }
        else if (!w.named)
            w.kg = declaredKg > 1.001f || (declaredKg > 0.f && declaredKg < 0.999f) ? std::clamp(declaredKg, 0.008f * litres, 0.35f * litres + 0.5f) : byBox;
        if (!hands)
        {
            float d[3] = { size.x, size.y, size.z };
            std::sort(d, d + 3);
            hands = w.kg >= 12.f || (d[0] >= 10.f && d[1] >= 16.5f && d[2] >= 21.5f) ? 2 : 1;
        }
        if (model && *model == '*')   // a map's own piece (a power plug in an unseen box): light, never in the way of the story
        {
            w.kg = std::min(w.kg, 3.f);
            hands = 1;
        }
        // Any other weapon lying around: one hand holds it. Heavy, it was let go at once whenever it could not be taken
        // (user 2026-12-25: a soldier's MP5 with full ammo).
        if (model && !w.named && (std::strstr(model, "weapons/w_") || std::strstr(model, "weapons\\w_")))
        {
            w.kg = std::min(w.kg, 5.f);
            hands = 1;
        }
        w.hands = hands;
        return w;
    }

    // Not the whole table: its names are also in a cage ladder's of 1000 kg, a pile of tires', a fuel tank's.
    bool CanCarry(const char* model, float declaredKg, float most)
    {
        // An office chair is 50 kg in the game: it lit and could be gripped, the lift was refused (user 2026-12-27 / 28).
        constexpr float kMostNamed = 300.f;   // heavier is a wall to the hands too (vr_prop_push.cpp kMaxPushMassKg)
        if (!(declaredKg > 0.f) || declaredKg <= most)
            return declaredKg > 0.f;
        const What own = Of(model, declaredKg, V3{});
        return declaredKg <= kMostNamed && own.named && own.kg <= most;
    }

    bool RoomForTwo(const char* model, const V3& size)
    {
        float d[3] = { size.x, size.y, size.z };
        std::sort(d, d + 3);
        return model && *model != '*' && (d[2] >= 17.f || (d[2] >= 12.f && d[1] >= 9.f));
    }

    void Swing::Reset(const M34& at)
    {
        m_On = true;
        m_At = m_Want = at;
        m_Vel = m_Spin = m_WantVel = m_WantSpin = V3{};
    }

    void Swing::GoOn(const M34& at, const M34& want, const Swing& from)
    {
        const Swing f = from;
        Reset(at);
        m_Want = want;
        if (!f.m_On)
            return;
        m_Vel = f.m_Vel;
        m_Spin = f.m_Spin;
        m_WantVel = f.m_WantVel;
        m_WantSpin = f.m_WantSpin;
    }

    float Inertia(const Load& load)
    {
        return load.kg * (Dot(load.centre, load.centre) + Dot(load.size, load.size) / 12.f + 1.f);
    }

    void Swing::Pushed(const M34& to, float dt)
    {
        if (!m_On || dt <= 0.f)
            return;
        m_Vel = m_Vel + Capped((to.Origin() - m_At.Origin()) * (1.f / dt), 400.f);
        m_Spin = m_Spin + Capped(TurnBetween(m_At, to) * (1.f / dt), 20.f);
        // They rub: a thing wedged against another comes to rest.
        const float keep = std::exp(-dt / 0.06f);
        m_Vel = m_WantVel + (m_Vel - m_WantVel) * keep;
        m_Spin = m_WantSpin + (m_Spin - m_WantSpin) * keep;
        m_At = to;
    }

    M34 Swing::Step(const M34& want, const Load& load, float dt)
    {
        // The arm: a spring of kArm on the load, no more force than a person has. The wrist likewise; two hands turn a
        // thing with the distance between them.
        constexpr float kArm = 1600.f, kArmN = 150.f * 39.37f, kWrist = 120000.f;
        constexpr float kMaxOff = 9.f, kMaxTilt = 0.78f, kStep = 0.003f;
        constexpr float kMaxBlow = 300.f, kMaxHit = 90.f, kMaxHitSpin = 6.f;   // kg u/s, u/s, rad/s
        constexpr float kSag = 0.5f;   // of what it would hang down on that spring: people hold against it
        const bool two = load.apart > 0.f;
        const float kg = load.kg;
        if (!m_On || dt <= 0.f || dt > 0.1f || Len(want.Origin() - m_Want.Origin()) > 40.f)
        {
            Reset(want);
            return want;
        }
        if (kg < 0.12f)   // a pencil
        {
            Reset(want);
            return want;
        }
        const float w = std::clamp(std::sqrt(kArm * (two ? 3.f : 1.f) / kg), 9.f, 70.f);
        const float most = std::max(kArmN * (two ? 3.2f : 1.f), 1.4f * kg * kGravity) / kg;   // u/s^2
        const float inertia = Inertia(load);
        const float wr = std::clamp(std::sqrt((two ? kArm * 3.f * load.apart * load.apart * 0.25f : kWrist) / inertia), two ? 8.f : 11.f, 70.f);
        const V3 gravity{ 0.f, 0.f, -kGravity };
        // One hand: its weight tilts it by kMaxHang at most, and a move of the hand turns it only in part. With all of both, a
        // part held off its middle stayed behind the turning wrist and then fell over its top (user 2026-12-29: "cliffs"; 5 kg,
        // the hand at a steady 60 deg/s: 28..108 deg/s, 45 deg off the hand in his log). The weight is in the arm above.
        constexpr float kMaxHang = 0.12f, kSwung = 0.6f;
        const float hang = kg * kGravity * Len(load.centre);
        const float weigh = two ? 1.f : std::min(1.f, kMaxHang * wr * wr * inertia / std::max(hang, 1.f)), swung = two ? 1.f : kSwung;
        const V3 vel = (want.Origin() - m_Want.Origin()) * (1.f / dt), spin = TurnBetween(m_Want, want) * (1.f / dt);
        const V3 from = m_Want.Origin();
        const M34 turnFrom = m_Want;
        const int n = std::max(1, static_cast<int>(std::ceil(dt / kStep)));
        const float h = dt / n;
        // Tracking noise is not a swing: the hands' speed a little smoothed.
        const float smooth = 1.f - std::exp(-h / 0.012f);
        V3 p = m_At.Origin();
        // Further off than it may hang (GoOn): from there it only comes closer.
        const float mostOff = std::max(kMaxOff, Len(p - from)), mostTilt = std::max(kMaxTilt, Len(TurnBetween(turnFrom, m_At)));
        // What presses on it. A blow counts at once, no harder than a wrist lets it go.
        const Touch& touch = load.touch;
        if (touch.on)
        {
            const V3 touchedAt = m_At.Point(touch.at);
            const V3 blow = Capped(touch.hit, kMaxBlow);
            m_Vel = m_Vel + Capped(blow * (1.f / kg), kMaxHit);
            m_Spin = m_Spin + Capped(Cross(touchedAt - p, blow) * (1.f / inertia), kMaxHitSpin);
        }
        for (int i = 1; i <= n; ++i)
        {
            const float t = static_cast<float>(i) / n;
            m_WantVel = m_WantVel + (vel - m_WantVel) * smooth;
            m_WantSpin = m_WantSpin + (spin - m_WantSpin) * smooth;
            const V3 goal = from + (want.Origin() - from) * t;
            const M34 goalTurn = Turned(turnFrom, spin * (dt * t));
            // It follows the hands; the arm pulls it there and holds it up.
            const V3 a = Capped((goal - p) * (w * w) + (m_WantVel - m_Vel) * (2.f * 0.85f * w), most) + gravity * kSag;
            V3 press, twist;   // by what touches it, as far as it is still in the way
            if (touch.on)
            {
                const V3 r = m_At.Dir(touch.at);
                const float in = touch.depth - Dot(p + r - touch.where, touch.into);
                press = touch.into * std::clamp(kArm * in, 0.f, kArmN);
                twist = Cross(r, press);
            }
            m_Vel = m_Vel + (a + press * (1.f / kg)) * h;
            p = p + m_Vel * h;
            const V3 off = p - goal;
            if (Len(off) > mostOff)
            {
                p = goal + Unit(off) * mostOff;
                m_Vel = m_WantVel;
            }
            // Its own weight, and being swung, turn it about the hand.
            const V3 lever = m_At.Dir(load.centre);
            const V3 turning = Cross(lever, gravity * weigh - Capped(a, 1500.f) * swung) * (kg / inertia);
            const V3 b = TurnBetween(m_At, goalTurn) * (wr * wr) + (m_WantSpin - m_Spin) * (2.f * 0.8f * wr) + turning + twist * (1.f / inertia);
            m_Spin = m_Spin + b * h;
            m_At = Turned(m_At, m_Spin * h);
            const V3 tilt = TurnBetween(goalTurn, m_At);
            if (Len(tilt) > mostTilt)
            {
                m_At = Turned(goalTurn, Capped(tilt, mostTilt));
                m_Spin = m_WantSpin;
            }
        }
        Square(m_At);
        m_At = At(m_At, p);
        m_Want = want;
        return m_At;
    }

    void Pair::Begin(const M34& prop, const M34 hand[2])
    {
        const M34 inv = Inverse(prop);
        for (int h = 0; h < 2; ++h)
        {
            m_At[h] = inv.Point(hand[h].Origin());
            m_Turn[h] = Mul(Inverse(hand[h]), prop);
        }
        m_Width = Len(hand[0].Origin() - hand[1].Origin());
    }

    float Pair::Apart(const M34 hand[2]) const { return Len(hand[0].Origin() - hand[1].Origin()) - m_Width; }

    M34 Pair::Prop(const M34 hand[2]) const
    {
        // Both wrists turn it, half each; the line from hand to hand decides the rest, the more the further they are apart.
        const M34 a = Mul(hand[0], m_Turn[0]), b = Mul(hand[1], m_Turn[1]);
        M34 turn = Turned(a, TurnBetween(a, b) * 0.5f);
        const V3 is = turn.Dir(m_At[1] - m_At[0]), should = hand[1].Origin() - hand[0].Origin();
        const float share = std::clamp((m_Width - 3.f) / 6.f, 0.f, 1.f);
        const V3 u = Unit(is), v = Unit(should), axis = Cross(u, v);
        const float sn = Len(axis);
        if (sn > 1e-6f)
            turn = Turned(turn, axis * (share * std::atan2(sn, Dot(u, v)) / sn));
        Square(turn);
        const V3 mid = (hand[0].Origin() + hand[1].Origin()) * 0.5f;
        return At(turn, mid - turn.Dir((m_At[0] + m_At[1]) * 0.5f));
    }

    float TipHeight(const M34& prop, const V3& size, const V3& way)
    {
        const V3 l = PropWeight::Inverse(prop).Dir(Unit({ way.x, way.y, 0.f }));
        // As an ellipse: a round barrel is as wide whichever way its box is turned.
        return 0.5f * Len({ l.x * size.x, l.y * size.y, l.z * size.z }) / kFriction;
    }

    V3 Steady(const M34& prop, const V3& spin, const V3& size, float kg, float dt, V3& apart)
    {
        constexpr float kLag = 0.1f, kArm = 8.f;
        const V3 w = PropWeight::Inverse(prop).Dir(spin);
        const V3 turn = prop.Dir({ w.x * (size.y * size.y + size.z * size.z), w.y * (size.x * size.x + size.z * size.z), w.z * (size.x * size.x + size.y * size.y) })
            * (-kg / 12.f * (1.f - std::exp(-dt / kLag)));
        const V3 across = std::fabs(turn.z) > 0.7f * Len(turn) ? V3{ 1.f, 0.f, 0.f } : V3{ 0.f, 0.f, 1.f };
        apart = Unit(Cross(turn, across)) * kArm;
        return Cross(turn, apart) * (1.f / (kArm * kArm));
    }

    V3 Pull(const M34& prop, const V3& hand, const V3& grip, const V3& gripVel, const V3& centre, const V3& size, float kg, float feltKg, float share, float dt)
    {
        constexpr float kTau = 0.07f, kLag = 0.035f;   // to the hand; to that speed (called more often than the physics step: no overshoot)
        const V3 way = hand - grip;
        const V3 want = Capped(way * (1.f / kTau), std::clamp(2600.f / std::max(feltKg, 1.f), 60.f, 180.f)) - gripVel;
        // What the grip feels of the mass: less off its middle, where the prop turns instead. Taken as a box; with the
        // mass guessed too high there, a barrel held at its side turned back and forth every frame (user 2026-12-25).
        const V3 r = grip - centre;
        const V3 ease{ 12.f / std::max(size.y * size.y + size.z * size.z, 12.f), 12.f / std::max(size.x * size.x + size.z * size.z, 12.f),
            12.f / std::max(size.x * size.x + size.y * size.y, 12.f) };
        auto answer = [&](const V3& f) {   // the grip's speed after a push f, for 1 kg
            const V3 t = PropWeight::Inverse(prop).Dir(Cross(r, f));
            return f + Cross(prop.Dir({ t.x * ease.x, t.y * ease.y, t.z * ease.z }), r);
        };
        const V3 a = answer({ 1.f, 0.f, 0.f }), b = answer({ 0.f, 1.f, 0.f }), c = answer({ 0.f, 0.f, 1.f });
        // Sideways and up apart from each other. Worked out together, as for a prop in the air, every pull up came with a push
        // sideways against the tipping, and the floor does that already: a hand held still over its grip shoved a barrel
        // about with most of its weight (tour 2026-12-27). One arm lifts only so much.
        const float give = kg * (1.f - std::exp(-dt / kLag)), weight = kg * kGravity * dt;
        const float flat = a.x * b.y - b.x * a.y;   // 1 or more, as c.z
        V3 push{ (want.x * b.y - b.x * want.y) / flat * give, (a.x * want.y - want.x * a.y) / flat * give,
            std::clamp(want.z / c.z * give, -0.5f * weight, share * weight) };
        const float level = std::sqrt(push.x * push.x + push.y * push.y), mostLevel = 2.2f * weight;   // the floor holds it with up to its weight
        if (level > mostLevel)
        {
            push.x *= mostLevel / level;
            push.y *= mostLevel / level;
        }
        return push;
    }
}
