#pragma once
// First person in Raz's body: his arms follow the controllers (two-bone IK),
// in psyvr_logic.dll so it can be tuned with a hot reload. Experimental
// (docs/findings.md, 2026-11-27 "Raz's skeleton" and "First person in Raz's
// body").
//
// The shim (game_psy.cpp) calls body_arms after Raz's entity update, with his
// bones as the game just built them, and applies the answer to the bones'
// matrices for this frame only (the next update starts from the animation
// again). Everything is in Raz's skeleton space: his own frame, +x his left,
// +y up, +z forward, game units, row vectors (p' = p * M, translation in row
// 3), the space of a bone's + 0x00 matrix.

#include "vr_math.h"

namespace psyvr
{
    struct BodyArmIn
    {
        bool ok;                    // the bones were found
        bool shoulder_ok;
        Mat4 shoulder;              // shoulderJA's + 0x00 (the collarbone's joint)
        Mat4 upper;                 // armJA's + 0x00 (shoulder joint; the bone runs along its x)
        Mat4 fore;                  // armJB's (the elbow)
        Mat4 wrist;                 // wristJA's
        // Joint positions that give the hand's own directions: wrist -> hand
        // (along the hand), pinky -> index knuckle (across it, toward the thumb side).
        float hand_pos[3];          // handJA
        float index_pos[3];         // indexJA
        float pinky_pos[3];         // pinkyJA
        bool hand_ok;               // a tracked controller
        Mat4 hand_room;             // its grip pose, room metres (vr_hand_in_room_metres)
    };

    struct BodyArmsIn
    {
        BodyArmIn arm[2];           // 0 left, 1 right
        Mat4 raz_world;             // skeleton space -> world (Raz's body matrix)
        float seat_pos[3];          // the seat the eyes were placed on (god_frame's last answer)
        float seat_rot[3][3];
        float seat_scale;
        float units_per_metre;      // [vr] world_scale
        int mode;                   // [body] arms: 1 hands only, 2 the whole arm
        float hand_scale;           // [body] hand_scale
    };

    // Per arm, rigid moves in skeleton space: a bone's matrices become
    // old * delta. `shoulder` for the collarbone's bones (shoulderJA,
    // shoulderJEnd), `upper` for the upper arm's (armJA, the inner elbow),
    // `fore` for the forearm's (armJB, armJEnd), `hand` for the wrist and
    // everything under it (hand, fingers).
    // Hands only (`fold`): the hand's move as above, and instead of moves
    // the upper arm's bones are folded to `upper_point` and the forearm's to
    // `fore_point` (every vertex of theirs drawn at that point); the shim
    // folds the rest of the body (shoulders included) to one point.
    struct BodyArmOut
    {
        bool ok;
        Mat4 shoulder, upper, fore, hand;
        bool fold;
        float upper_point[3], fore_point[3];
    };

    struct BodyArmsOut
    {
        BodyArmOut arm[2];
    };

    void body_arms(const BodyArmsIn& in, BodyArmsOut& out);

    // The whole drawn body under the head: turned toward the head's heading
    // ([body] turn_deadzone / turn_seconds) and slid level so the eye point
    // ([body] eye_forward in front of his neck) is under the head. One rigid
    // move in skeleton space for every bone of his body and pack: old * move.
    // Only the drawing; Raz himself (position, facing) is the game's.
    struct BodyPoseIn
    {
        Mat4 raz_world;             // skeleton space -> world
        float seat_pos[3];
        float seat_rot[3][3];
        float seat_scale;
        float units_per_metre;
        bool head_ok;
        Mat4 head_room;             // vr_head_in_room_metres
        bool restart;               // the view just started: face the head at once
        float dt;                   // seconds since the last call
        float grav[3][3];           // the seats' frame, local -> world (GodSeatState::grav):
                                    // the body turns about its Y and keeps its height along it
    };

    struct BodyPoseOut
    {
        bool ok;
        Mat4 move;
        float turn;                 // radians about the seats' up (grav's Y) from Raz's facing to the drawn body's
    };

    void body_pose(const BodyPoseIn& in, BodyPoseOut& out);
}
