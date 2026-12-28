#pragma once
// What a carried prop weighs and how that feels in the hands. No game types here: tools/tests/prop_weight_test.cpp runs
// vr_prop_weight.cpp by itself. The game's side is vr_heavy_props.cpp.
//
// The weight is the hand's: the prop's physics mass in the game stays as the map has it.
#include "vr_finger_fit.h"

namespace PropWeight
{
    using FingerFit::M34;
    using FingerFit::V3;

    constexpr float kGravity = 386.f;   // u/s^2, 1 u = 1 inch

    struct What
    {
        float kg = 1.f;
        int hands = 1;        // 2 = too heavy or too big for one hand
        bool named = false;   // from the table, not from the game's mass
    };
    // model: any path; declaredKg: the prop's own mass in the game (1 = nobody set it); size: its box, units.
    What Of(const char* model, float declaredKg, const V3& size);
    // The hands take it, by its mass in the game; most = the game's own pickup limit. A thing with a weight of its own in the
    // table goes by that one, whatever the map gave it.
    bool CanCarry(const char* model, float declaredKg, float most);
    // The second hand finds a place on it (a chair, a box, a plank; not a can or a map's own piece, a power plug).
    bool RoomForTwo(const char* model, const V3& size);

    // Something in the other hand (that hand, a weapon) against the held thing: pressed on it, that arm is a spring too, so
    // the two share the way.
    struct Touch
    {
        V3 at;                // the place on it, in the hold's own frame
        V3 where;             // ... where that was (`want`'s space, as `into` and `hit`)
        V3 into;              // the way it presses, length 1
        float depth = 0.f;    // how far past that the other hand would be, had it not stopped there
        V3 hit;               // the blow of a new contact (kg u/s), for one Step
        bool on = false;
    };

    // One thing on a hand (or between two): it hangs on the arm's strength. It sags, comes along late when it is swung,
    // goes up slower than down, and tips toward its heavy end as far as the wrist cannot hold it.
    struct Load
    {
        float kg = 1.f;       // felt: times the "Prop weight" setting
        V3 centre;            // the thing's middle, from what holds it (`want`'s frame)
        V3 size;
        float apart = 0.f;    // two hands: how far from each other (units), 0 = one hand
        Touch touch;
    };
    float Inertia(const Load& load);   // about the hand
    class Swing
    {
    public:
        void Reset(const M34& at);
        // Goes on from another hold of the same thing: it is at `at`, the hands now put it at `want`.
        void GoOn(const M34& at, const M34& want, const Swing& from);
        // want: where the hands put it (tracking space, z up, units). Where it is now.
        M34 Step(const M34& want, const Load& load, float dt);
        bool Running() const { return m_On; }
        const M34& Now() const { return m_At; }
        // Something it ran into put it there in the last Step's time: the way it did not go is no speed either.
        void Pushed(const M34& to, float dt);
    private:
        bool m_On = false;
        M34 m_At, m_Want;
        V3 m_Vel, m_Spin;   // against the hands
        V3 m_WantVel, m_WantSpin;
    };

    // One thing in two hands: where the hands put it, from how they were when both had it.
    class Pair
    {
    public:
        void Begin(const M34& prop, const M34 hand[2]);
        M34 Prop(const M34 hand[2]) const;
        float Apart(const M34 hand[2]) const;   // hands further from each other than they were (units; negative = closer)
        float Width() const { return m_Width; }
        V3 Middle() const { return (m_At[0] + m_At[1]) * 0.5f; }   // of the hands, in the prop's frame
    private:
        V3 m_At[2];     // the hands in the prop's frame
        M34 m_Turn[2];  // prop's turn in each hand
        float m_Width = 0.f;
    };

    // A hand that holds a prop it cannot lift: the push it gives it in one physics step (kg u/s, at the grip).
    // share: of the prop's weight it can lift (one hand on a barrel: tips it, never picks it up).
    // prop: its pose (size is along its own axes).
    V3 Pull(const M34& prop, const V3& hand, const V3& grip, const V3& gripVel, const V3& centre, const V3& size, float kg, float feltKg, float share, float dt);
    // One hand's pull along `way` topples a thing gripped higher than this above its lowest point; below it, it slides.
    // size: its box, prop: its pose. A barrel: three quarters of the way up; a desktop monitor: higher than it is.
    constexpr float kFriction = 0.43f;   // the floor's, as people know it (the game's own is lower)
    float TipHeight(const M34& prop, const V3& size, const V3& way);
    // ... and its grip against turning: two pushes, one each way, `apart` from each other (first at grip + apart, second at grip).
    V3 Steady(const M34& prop, const V3& spin, const V3& size, float kg, float dt, V3& apart);

    M34 Inverse(const M34& m);                      // of a turn and a move
    M34 Turned(const M34& m, const V3& w);          // m's axes turned about w (length = angle); its place stays
    V3 TurnBetween(const M34& a, const M34& b);     // the w that takes a's axes onto b's
}
