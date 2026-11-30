#pragma once
// Matrix maths: the poses, the eye projections and first person's arms.
//
// Conventions:
//
//  * Row-vector maths: clip = position * M. So M's rows are what a
//    column-vector library would call columns.
//
//  * The game's world-view-projection is in vertex shader constants c6..c9,
//    one column of M in each (psy_stereo_math.h; docs/shaders.md).

#include <cstdint>

namespace psyvr
{
    struct Mat4
    {
        float m[4][4];      // m[row][col], row-vector convention

        static Mat4 identity();
    };

    Mat4 operator*(const Mat4& a, const Mat4& b);

    Mat4 translation(float x, float y, float z);

    // Fold an angle back into -pi..pi. Subtracting a recentring offset from
    // a heading can land outside it, and a camera that swings the long way
    // round is the visible result.
    float wrap_pi(float radians);

    // Inverse of a rotation-plus-translation.
    Mat4 rigid_inverse(const Mat4& m);

    // Rotation about the vertical axis of the engine's view space, which is
    // where a heading lives.
    Mat4 yaw_rotation(float radians);

    // Rigid row-vector rotation taking one direction to another. Used by the
    // first-person arm solver; returns identity for a degenerate direction.
    Mat4 rotation_between(const float* from3, const float* to3);

    // Rigid row-vector rotation about the axis rv/|rv| by |rv| radians, turning
    // counter-clockwise looking down the axis toward the origin (right-hand
    // rule: rv = (0,0,pi/2) takes +x to +y, as rotation_between does). Identity
    // for a zero or non-finite vector.
    Mat4 rotation_from_vector(const float rv3[3]);

    // Keep the wrist within the two animated arm lengths, and preserve the
    // original elbow's bend side. Returns false for a degenerate arm.
    bool solve_two_bone_arm(const float* shoulder3, const float* elbow3,
                            const float* wrist3, const float* target3,
                            float* solved_elbow3, float* solved_wrist3);

    // A hand's twist about its own line. `axis` is that unit line, `across`
    // and `third` the unit directions at right angles to it and each other,
    // `neutral` where `across` would point with no twist (any length, need not
    // be at right angles). Turns across and third back about the axis so that
    // across is at most max_radians from neutral.
    void limit_twist(const float* axis3, const float* neutral3, float max_radians,
                     float* across3, float* third3);

    // The shortest rigid rotation from identity to `rotation`, scaled by a
    // fraction (first person's arms, body_ik.cpp).
    Mat4 rotation_fraction(const Mat4& rotation, float fraction);

    // General 4x4 inverse. Returns false if the matrix is singular.
    bool invert(const Mat4& m, Mat4* out);

    // --- Underworld's conventions (the Underworld mod's docs/AUDIT.md 9.4, 9.5, 11.2) ----------
    // OpenXR poses are 3x4 column-vector, right-handed, y up, -z forward,
    // metres. The game's view space is row-vector, left-handed, +z forward,
    // in game units.

    // An OpenXR pose as a game-view-space transform: z mirrored
    // (R' = S R S, t' = S t, S = diag(1, 1, -1)), the rotation transposed
    // for row vectors, translation scaled to game units.
    Mat4 game_from_xr_pose(const float pose34[3][4], float world_scale);

    // Yaw of a pose about +y (radians): 0 looking along -z, as OpenXR
    // reports it; the sign is the one xr_recentre_inverse removes.
    float xr_pose_yaw(const float pose34[3][4]);

    // The inverse of "yaw about y, then move to pos": applying it to a pose
    // gives that pose relative to a recentred origin.
    void xr_recentre_inverse(float yaw, const float pos3[3], float out34[3][4]);

    // A D3D left-handed row-vector perspective from the four tangents of an
    // eye's field of view (left, right, down, up; down is negative).
    Mat4 d3d_projection(float tan_left, float tan_right, float tan_down,
                        float tan_up, float near_z, float far_z);

    // A ScreenMatrix "depth" draw whose view depth sits at the pass's near
    // plane (within 2%) is a camera-attached full-view quad (the underwater
    // effect, the camcorder overlay; the Underworld mod's AUDIT 18.7), not a world point. False
    // for a NaN, a depth <= 0 or a near plane <= 0.
    bool is_camera_attached(float view_depth, float near_z);

    // --- Ghost hand look (vr_hands.cpp; from the Underworld mod) ------------
    // Rim term pow(1 - |n.v|, 2): 0 facing the viewer, 1 at the silhouette.
    // n is a surface normal, to_eye the vector from the surface to the eye
    // (neither need be unit; a zero vector gives 0).
    float hand_rim_term(const float n[3], const float to_eye[3]);
    // ARGB: dark grey 0x404448 at `opacity` blended toward light 0xDDE6F0 at
    // min(1, opacity * 2.5) by `rim` (0..1), alpha blended the same way.
    uint32_t hand_ghost_colour(float rim, float opacity);
    // p moved `distance` along the unit-length normal n.
    void hand_hull_offset(const float p[3], const float n[3], float distance, float out[3]);
    // Signed volume (sum of a.(b x c) / 6, about the centroid) of a triangle
    // list over vertices of 6 floats (position then normal). Positive when
    // the triangles are wound so the formula's normal (b-a)x(c-a) points
    // out of the mesh. Multiplying by det3(view) gives it in view space.
    float hand_mesh_signed_volume(const float* xyz_normal, int vertex_count,
                                  const uint16_t* indices, int index_count);
    // Determinant of the upper-left 3x3.
    float mat3_determinant(const Mat4& m);
}
