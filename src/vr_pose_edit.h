#pragma once

#include <cstdint>

// Per-model hand edits from VR/hand_poses.txt, written by the desktop editor
// (tools/hand_pose_editor). Lines:
//
//   <model key> <slot> <bone> <rx> <ry> <rz>     finger joint turn (degrees)
//   <model key> scale <factor>                   held item size (grenade), 0.5 .. 2
//   <model key> mag move <fwd> <side> <out>      held magazine moved (cm)
//   <model key> mag turn <tilt> <roll> <spin>    held magazine turned (degrees)
//   <model key> <slot> controller move <fwd> <left> <up>      (cm)
//   <model key> <slot> controller turn <pitch> <yaw> <roll>   (degrees)
//   flare <scale|tilt|side_tilt|grip|forward|up|left|finger_curl|index_curl|thumb_curl|thumb_swing> <value>
//       the carried flare in the fist (the FLARE IN HAND rows, same units)
//
// model key: the viewmodel's file name without folder or .mdl ("v_mp5"),
// optionally "@<checksum hex>" (studiohdr_t checksum) for one exact model
// file, so a workshop v_mp5 and Black Mesa's own are tuned apart. An exact
// entry wins over a name-only one, per slot (and per scale / mag line).
// slot: grip (gun hand on the gun), support (off hand on the gun), mag
// (magazine / speed loader / shell / bolt in the off hand), bolt (MP5 handle,
// glock slide), pin_hold, pin_pulled (grenade pin).
// bone: L_/R_ Thumb|Index|Middle|Ring|Pinky 1..3.
//
// Handles, valves and buttons in the world, keyed by their model's file name
// ("faf_lever_handle", "door01_left"; Hold() below):
//   <prop> hold|point|flat <bone> <rx> <ry> <rz>
//   <prop> hold hand move <fwd> <side> <palm>    (cm)
//   <prop> hold hand turn <tilt> <roll> <spin>   (degrees)
// hold = the fist on a lever, door handle, valve, knob, tram lever or mounted
// gun; point = the finger at a small button; flat = the open hand at a big
// button, charger, vent or push bar. One entry serves both hands: values are
// the left hand's, mirrored for the right (R_ bones in the file are mirrored
// back on reading). "any_button" / "any_flat" apply to every prop without an
// entry of its own. hand move / turn go on top of the grip tuning rows, along
// / about the hand's own frame (fwd = wrist -> middle finger base, side =
// towards the index finger, palm = out of the palm), round the held point.
//
// Joint j turns as joint_new = parent_new * inv(parent_old) * joint_old * R,
// R = Rz(rz) * Ry(ry) * Rx(rx): the finger beyond it follows.
// mag move / turn: along / about the hand frame of the baked clip pose
// (HandFrame): fwd = wrist -> middle finger base, side = towards the index
// finger, out = fwd x side (out of the palm on the left hand). The turn is
// tilt about side, then roll about fwd, then spin about out, round the
// magazine centre; then the move.
// controller move / turn: the controller moved / turned in its own frame
// (x fwd, y left, z up; pitch + = nose up, yaw + = left, roll + = right;
// R = Rz(yaw) * Ry(-pitch) * Rx(roll)) relative to the hand, as the editor's
// controller ghost shows it. In play the hand (the glove, or the gun with
// its hand and its aim) moves the other way: hand_new = C * inv(T) * inv(C)
// * hand, C = the controller pose the hand follows.
//
// The file is read again when it changes (checked at most twice a second),
// so the editor's saves show in a running game.
//
// The mod also writes VR/hand_frames.txt for the editor: where each
// controller sits relative to the hand's wrist bone, per model and slot, as
// seen in play, and which controller models are in use (the editor draws
// them as a ghost).
namespace PoseEdit
{
    enum Slot { kGrip = 0, kSupport, kMag, kBolt, kPinHold, kPinPulled, kHold, kPoint, kFlat, kSlotCount };

    // Joint order: thumb, index, middle, ring, pinky; 3 each (base first),
    // as ClipHandPose::Pose::fingers.
    struct Offsets
    {
        float rot[15][3]{};   // rx ry rz, degrees
        bool any = false;
    };

    struct MagPlace
    {
        float move[3]{};      // cm along fwd, side, out
        float turn[3]{};      // degrees: tilt, roll, spin
        bool any = false;
    };

    struct CtlOffset
    {
        float move[3]{};      // cm along the controller's fwd, left, up
        float turn[3]{};      // degrees: pitch, yaw, roll
        bool any = false;
    };

    // Re-reads VR/hand_poses.txt if it changed (cheap; the flare lines apply
    // with no viewmodel drawn).
    void Poll();
    // Called with every viewmodel draw: the model whose edits apply now.
    void NoteViewmodel(const char* modelPath, int checksum);
    // The edits for a slot of the current viewmodel; false (out cleared) if none.
    bool Current(int slot, Offsets& out);
    // Held item size for the current viewmodel (1 = as drawn).
    float ItemScale();
    // Held magazine move / turn for the current viewmodel; false if none.
    bool CurrentMagPlace(MagPlace& out);
    // Controller offset of a slot of the current viewmodel; false if none.
    bool CurrentCtlOffset(int slot, CtlOffset& out);
    // T's rotation (controller frame) of an offset.
    void CtlRotation(const CtlOffset& o, float R[3][3]);
    // The move that puts a hand drawn at controller pose (origin, f r u) where
    // the slot's controller offset wants it: D = C * inv(T) * inv(C), 3x4 rows,
    // world. unitsPerCm scales the move. False (D = identity) without an offset.
    bool HandDelta(int slot, const float origin[3], const float f[3], const float r[3], const float u[3],
        float unitsPerCm, float D[12]);
    // The edits for a hand on a prop (kHold / kPoint / kFlat), for the left or
    // right glove, scaled by amount (0..1, a pose blending in). prop: model
    // file name, with or without .mdl. place: the hand's own move / turn
    // (MagPlace: cm, degrees), left hand's values. False: none.
    bool Hold(const char* prop, int slot, bool right, float amount, Offsets& joints, MagPlace& place);
    // MagPlace's turn (tilt about side, roll about fwd, spin about out) for
    // axes H (rows fwd, side, out); mirrored: H is the mirror image (right hand).
    void PlaceRotation(const MagPlace& m, const float H[3][3], bool mirrored, float R[3][3]);
    // Slot of a ClipHandPose::Id (kNone -> -1).
    int SlotForClipPose(int clipId);

    // Hand frame of a baked clip pose (fingers relative to the wrist, model
    // units): rows fwd, side, out as unit vectors in the wrist frame. False
    // if the joints are degenerate.
    bool HandFrame(const float fingers[15][12], float H[3][3]);

    // Apply to 15 joint matrices (3x4 rows) that share one frame whose
    // parent of each base joint is left alone (wrist-relative poses, or
    // model / world space bones). mats[j] may be null (joint missing).
    void ApplyChain(const Offsets& o, float* const mats[15]);
    // Same on a [15][12] block.
    void ApplyRel(const Offsets& o, float rel[15][12]);

    // Records where a controller sits relative to a drawn wrist bone, for the
    // editor's controller ghost. wristAxes: the bone's x y z axes (world,
    // any length); wristOrigin: its origin; unit: game units per model unit
    // of that hand; ctrlOrigin / f r u: the controller pose the hand follows.
    // Kept per current viewmodel and slot once it holds still for a moment;
    // written to VR/hand_frames.txt when it changed. right: the gun hand.
    // The controller family / system in use (render model folders and which
    // pose each hand follows). Cheap when unchanged.
    void NoteControllers(uint32_t family, const char* systemName, bool aimPose);
    void NoteHandFrame(int slot, bool right, const float wristAxes[3][3], const float wristOrigin[3], float unit,
        const float ctrlOrigin[3], const float f[3], const float r[3], const float u[3], float unitsPerMeter);
}
