#pragma once
// The mod's own VR hand: mesh data, skeleton, finger posing, CPU skinning and
// key points (docs/GOD_HANDS_PLAN.md 1.1 and 2.1). Pure maths: no config(),
// no game memory, no Windows calls, so mathtest links it. Rendering is done
// elsewhere.
//
// Model: WebXR "generic-hand" (see hand_mesh_data.h for the licence). Matrices
// are vr_math's Mat4: row-vector, v' = v * M, rows 0..2 axes, row 3 position.
//
// Model space = the glb's space (metres, right-handed): fingers point along
// -Y, +Z runs thumb side -> pinky side on both hands, the palm faces +X on the
// left hand and -X on the right hand. The wrist is NOT the origin (it sits
// near (+-0.037, 0.056, 0.008)); callers place the hand with model_to_world,
// whose translation can put the wrist where the controller's grip is.
//
// Joints use the OpenXR order: 0 wrist, 1..4 thumb (metacarpal, proximal,
// distal, tip), then index/middle/ring/pinky at 5/10/15/20 + (0 metacarpal,
// 1 proximal, 2 intermediate, 3 distal, 4 tip).

#include "vr_math.h"
#include <cstdint>

namespace psyvr
{
    constexpr int kHandJointCount = 25;
    constexpr int kJointWrist = 0;
    constexpr int kJointThumbTip = 4;
    constexpr int kJointIndexProximal = 6;
    constexpr int kJointIndexTip = 9;
    constexpr int kJointMiddleProximal = 11;

    // Joint of finger `finger` (0 thumb, 1 index, 2 middle, 3 ring, 4 pinky)
    // at `k` (thumb: 0 metacarpal, 1 proximal, 2 distal, 3 tip; others: 0
    // metacarpal, 1 proximal, 2 intermediate, 3 distal, 4 tip).
    inline int hand_joint(int finger, int k)
    {
        return finger == 0 ? 1 + k : 5 + 5 * (finger - 1) + k;
    }

    // Finger pose, modelled on the Legend mod's FingerPose.
    //  curl[5]   thumb, index, middle, ring, pinky: 0 open .. 0.9 a real fist
    //            (spread over the finger's joints; values past 0.9 curl on).
    //  splay[4]  index, middle, ring, pinky: sideways angle in radians from
    //            the rest pose, pinky-ward positive (middle is normally 0).
    //  thumb[4]  thumb[3] > 0: the thumb is solved toward the INDEX TIP (a
    //            pinch), weighted by thumb[3] (1 = tip on tip). thumb[0..2]
    //            (Legend's thumb target: forward, toward-pinky, palm-ward, in
    //            index-to-pinky knuckle spans) are carried and lerped but
    //            not used: that frame's origin is not known on this rig, and
    //            the pinch is what matters. 0 = thumb follows curl[0] only.
    struct HandPose
    {
        float curl[5];
        float splay[4];
        float thumb[4];
    };

    // Recorded in the Legend mod: thumb and index pinched (tip on tip), and a
    // relaxed hand.
    extern const HandPose kPosePinch;
    extern const HandPose kPoseRelaxed;

    // Per-field linear blend (t not clamped).
    HandPose hand_pose_lerp(const HandPose& a, const HandPose& b, float t);

    // Forward kinematics. hand 0 left, 1 right. out_joint_model: each joint's
    // matrix in model space (maps joint-local to model space). The rest pose
    // (zero curl/splay, thumb flag 0) equals the bind pose, inverse of
    // hand_inverse_bind().
    void hand_pose_joints(int hand, const HandPose& pose, Mat4 out_joint_model[kHandJointCount]);

    // CPU linear-blend skinning. out_xyz_normal: 6 floats per vertex, position
    // then unit normal, both in the space model_to_world maps to (a rigid map
    // with optional uniform scale is assumed for normals).
    void hand_skin(int hand, const Mat4 joints[kHandJointCount], const Mat4& model_to_world,
                   float* out_xyz_normal);

    // Key points in the space model_to_world maps to.
    struct HandPoints
    {
        float index_tip[3];
        float thumb_tip[3];
        float pinch[3];         // midpoint of thumb tip and index tip
        float palm_centre[3];   // midpoint of the wrist and the middle-finger proximal joint
        float palm_normal[3];   // unit, out of the palm
    };
    void hand_points(int hand, const Mat4 joints[kHandJointCount], const Mat4& model_to_world,
                     HandPoints* out);

    // Mesh accessors. Indices are triangle lists (counter-clockwise as in the glb).
    int hand_vertex_count();
    int hand_index_count();
    const uint16_t* hand_indices(int hand);
    // Bind-pose vertex positions, 3 floats per vertex (model space).
    const float* hand_bind_positions(int hand);
    // Inverse bind matrix of a joint (model space -> joint space at rest).
    Mat4 hand_inverse_bind(int hand, int joint);
    // Parent joint (-1 for the wrist).
    int hand_joint_parent(int joint);
}
