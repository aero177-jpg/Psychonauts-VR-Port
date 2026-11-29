#pragma once
// Matrix maths for building the per-eye projection.
//
// Conventions, because getting these wrong is the whole game:
//
//  * The engine uses row-vector maths: clip = position * M. So M's rows are
//    what a column-vector library would call columns.
//
//  * The four constant registers c0..c3 hold the *columns* of M. The shader
//    does `dp4 oPos.x, v0, c0`, so c0 dotted with the position gives clip.x,
//    which makes c0 column 0. Registers are stored here as 16 floats with
//    regs[i*4 + k] == M[k][i].
//
//  * Positions arriving from the vertex buffer are already in view space
//    (confirmed by disassembly and by 195 runtime samples), so an eye offset
//    is a plain translation in that space and composes with the projection.
//
// Rather than assume the game's near plane, far plane, or the sign of its Y
// scale, we read them back out of the matrix the game itself uploaded and
// build the eye matrix to match. That keeps us right even where we do not yet
// understand why the game chose a value -- its 8/7 aspect ratio, for one.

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

    // Rotation about the vertical axis of the engine's view space, which is
    // where a heading lives. Used to take the yaw back out of the head pose
    // once the game camera is carrying it.
    // Heading of the direction a matrix looks along, radians. One definition
    // used everywhere, because two spellings of it is how the horizon ended
    // up sloping.
    float yaw_of(const Mat4& m);

    // yaw_of for a head that may look steeply down or up. The forward
    // column's horizontal part shrinks to nothing there, so a small head
    // turn looking at the feet swung yaw_of by tens of degrees. This adds
    // the matrix's vertical axis (column 1), whose horizontal part lines up
    // with the facing direction as the forward column dips, weighted by the
    // forward column's vertical part squared: equal to yaw_of for any pure
    // yaw-and-pitch pose, and a head turn moves it at most about 1:1.
    float steady_yaw_of(const Mat4& m);

    // Fold an angle back into -pi..pi. Subtracting a recentring offset from
    // a heading can land outside it, and a camera that swings the long way
    // round is the visible result.
    float wrap_pi(float radians);

    // Inverse of a rotation-plus-translation. Used to rebuild the camera's
    // camera-to-world transform after the world-to-camera one has been
    // rotated, since the engine only recomputes that itself on one of the
    // several paths that reach the transform.
    Mat4 rigid_inverse(const Mat4& m);

    // Apply a heading to a bare vector, matching yaw_rotation exactly.
    void rotate_yaw(float* xyz, float radians);

    Mat4 yaw_rotation(float radians);

    // Controller-local visual hand correction. Angles are degrees around
    // X, then Y, then Z in the engine's row-vector convention.
    Mat4 hand_alignment_rotation(float x_degrees, float y_degrees,
                                 float z_degrees);

    // Place the rendered wrist relative to the controller origin in HMD
    // axes. The offset follows the headset, not controller rotation.
    Mat4 hand_pose_with_head_offset(const Mat4& controller_to_head,
                                    float x, float y, float z);

    // Rigid row-vector rotation taking one direction to another. Used by the
    // first-person arm solver; returns identity for a degenerate direction.
    Mat4 rotation_between(const float* from3, const float* to3);

    // Rigid row-vector rotation about the axis rv/|rv| by |rv| radians, turning
    // counter-clockwise looking down the axis toward the origin (right-hand
    // rule: rv = (0,0,pi/2) takes +x to +y, as rotation_between does). Identity
    // for a zero or non-finite vector.
    Mat4 rotation_from_vector(const float rv3[3]);

    // The inverse: the rotation vector (axis * angle, angle 0..pi) of the upper
    // 3x3 of `m`, which must be (near) orthonormal. False for a non-finite
    // matrix.
    bool rotation_to_vector(const Mat4& m, float rv3[3]);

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
    // fraction. Used by the gameplay HUD to retain a small, comfortable part
    // of the current head angle without temporal smoothing or drift.
    Mat4 rotation_fraction(const Mat4& rotation, float fraction);

    // Strip a heading out of a view matrix, keeping pitch and roll. Used
    // when the game camera has been given the yaw and the projection must
    // not apply it a second time.
    Mat4 remove_yaw(const Mat4& view, float yaw);

    // Give a view matrix a chosen heading, keeping pitch and roll. The camera
    // and the projection split the head rotation between them, and the split
    // moves with how often the engine rebuilds its camera -- so what the
    // projection owes is a residual, not a constant.
    Mat4 set_yaw(const Mat4& view, float wanted);

    // What the game told the GPU, recovered from its own constant registers.
    struct GameProjection
    {
        float sx, sy;       // x and y scale
        float ox, oy;       // off-centre offsets (zero for a symmetric frustum)
        float q;            // far / (far - near)
        float near_z;
        float far_z;
        bool  valid;        // false if the registers were not a projection
    };

    // Read a projection back out of c0..c3. Returns valid=false if the shape
    // is not a projection, which is how we avoid overwriting something else
    // that happens to live in those registers.
    GameProjection projection_from_registers(const float* regs16);

    // Off-centre projection from tangent half-angles, as OpenVR reports them.
    // `flip_y` negates the Y row to match a game that renders upside down --
    // this one does, its Y scale is negative.
    Mat4 projection_from_tangents(float tan_left, float tan_right,
                                  float tan_top, float tan_bottom,
                                  float near_z, float far_z,
                                  bool flip_y);

    // Rebuild the game's own projection from what we recovered. Used to prove
    // the conventions are right: it must reproduce the original registers.
    Mat4 projection_from_game(const GameProjection& gp);

    // Recover the depth terms of the projection folded into a world-view-
    // projection matrix.  The camera can change near/far without a matching
    // pure-projection upload; using stale depth terms to remove P shears the
    // recovered world transform.  X may contain any affine model transform:
    // columns 2 and 3 of X*P still carry q and q*near exactly.
    bool projection_depth_from_wvp(const Mat4& wvp,
                                   const GameProjection& shape,
                                   GameProjection* out);

    // Treat scale * source NDC as a point in a reference frustum, then move it
    // to the NDC position for the same ray in a target frustum. This is the
    // clip-space equivalent of drawing a mono surface through each headset
    // lens: the two render images differ, but the rays seen by the eyes agree.
    // W and depth are left exactly as the source produced them.
    Mat4 reproject_ndc_to_frustum(const Mat4& source,
                                  const Mat4& reference_projection,
                                  const Mat4& target_projection,
                                  float scale);

    // As above, but reinterpret the mono UI rays in a fixed reference view,
    // rotate that view by the headset, then project it through the live eye.
    // Identity view produces the ordinary head-locked correction exactly.
    Mat4 reproject_ndc_to_world_locked(const Mat4& source,
                                       const Mat4& reference_projection,
                                       const Mat4& target_projection,
                                       const Mat4& head_view_rotation,
                                       float scale);

    // An OpenVR pose (3x4 row-major, right-handed, metres) turned into a view
    // matrix in the engine's space. Three conversions at once -- inverse,
    // handedness, units -- and each is easy to get subtly wrong, so this is
    // kept separate from the OpenVR types purely so it can be tested.
    Mat4 view_from_pose(const float* pose34, float world_scale);

    // General 4x4 inverse. Returns false if the matrix is singular.
    //
    // Needed because not all geometry reaches the GPU in view space: world
    // geometry gets a full world-view-projection in c0..c3. Knowing the game's
    // own projection P, the world-view part is recovered as X = M * inverse(P),
    // which can then be re-composed with a different projection.
    bool invert(const Mat4& m, Mat4* out);

    // True if these registers hold a perspective transform whose w is an affine
    // function of position -- either a pure projection or something multiplied
    // by one. False for a 2D or orthographic pass, where w is constant.
    bool is_perspective_registers(const float* regs16);

    // Write a matrix back out as the four constant registers.
    void registers_from_matrix(const Mat4& m, float* out_regs16);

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

    // --- Hand look helpers (hand_draw.cpp; ghost and outline styles) -------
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
