#include "hand_model.h"
#include "hand_mesh_data.h"

#include <cmath>

namespace psyvr
{
    namespace
    {
        namespace md = hand_mesh_data;

        constexpr float kDeg = 0.017453293f;

        // ---- small vector helpers (3 floats) ----
        void v_set(float* o, float x, float y, float z) { o[0] = x; o[1] = y; o[2] = z; }
        void v_sub(float* o, const float* a, const float* b)
        {
            o[0] = a[0] - b[0]; o[1] = a[1] - b[1]; o[2] = a[2] - b[2];
        }
        float v_dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
        void v_cross(float* o, const float* a, const float* b)
        {
            const float x = a[1] * b[2] - a[2] * b[1];
            const float y = a[2] * b[0] - a[0] * b[2];
            const float z = a[0] * b[1] - a[1] * b[0];
            o[0] = x; o[1] = y; o[2] = z;
        }
        float v_len(const float* a) { return std::sqrt(v_dot(a, a)); }
        void v_norm(float* a)
        {
            const float l = v_len(a);
            if (l > 1e-12f) { a[0] /= l; a[1] /= l; a[2] /= l; }
        }

        // v * M for a point (with translation) / a direction (without).
        void xform_point(float* o, const float* v, const Mat4& m)
        {
            for (int j = 0; j < 3; ++j)
                o[j] = v[0] * m.m[0][j] + v[1] * m.m[1][j] + v[2] * m.m[2][j] + m.m[3][j];
        }
        void xform_dir(float* o, const float* v, const Mat4& m)
        {
            for (int j = 0; j < 3; ++j)
                o[j] = v[0] * m.m[0][j] + v[1] * m.m[1][j] + v[2] * m.m[2][j];
        }
        // v * transpose(rotation part of M): takes a model-space direction into
        // the frame whose axes are M's rows (valid for a rigid M).
        void xform_dir_inverse(float* o, const float* v, const Mat4& m)
        {
            for (int j = 0; j < 3; ++j)
                o[j] = v[0] * m.m[j][0] + v[1] * m.m[j][1] + v[2] * m.m[j][2];
        }

        // Rotation of `theta` radians about unit `a`, as a row-vector matrix
        // (v' = v*M turns v by theta about a, right-handed).
        Mat4 rot_axis(const float* a, float theta)
        {
            const float c = std::cos(theta), s = std::sin(theta), t = 1.0f - c;
            Mat4 r = Mat4::identity();
            // column-vector form Rc = cI + s[a]x + t a a^T; the row-vector
            // matrix is its transpose.
            r.m[0][0] = c + t * a[0] * a[0];
            r.m[0][1] = t * a[0] * a[1] + s * a[2];
            r.m[0][2] = t * a[0] * a[2] - s * a[1];
            r.m[1][0] = t * a[0] * a[1] - s * a[2];
            r.m[1][1] = c + t * a[1] * a[1];
            r.m[1][2] = t * a[1] * a[2] + s * a[0];
            r.m[2][0] = t * a[0] * a[2] + s * a[1];
            r.m[2][1] = t * a[1] * a[2] - s * a[0];
            r.m[2][2] = c + t * a[2] * a[2];
            return r;
        }

        // Axis and angle of a (rigid, rotation-only) row-vector matrix. Angle
        // in 0..pi; axis is left unchanged for a near-identity rotation.
        float axis_angle_of(const Mat4& m, float* axis)
        {
            const float tr = m.m[0][0] + m.m[1][1] + m.m[2][2];
            const float ax = m.m[1][2] - m.m[2][1];
            const float ay = m.m[2][0] - m.m[0][2];
            const float az = m.m[0][1] - m.m[1][0];
            const float sl = std::sqrt(ax * ax + ay * ay + az * az);   // 2 sin(angle)
            const float angle = std::atan2(sl * 0.5f, (tr - 1.0f) * 0.5f);
            if (sl > 1e-9f) { axis[0] = ax / sl; axis[1] = ay / sl; axis[2] = az / sl; }
            return angle;
        }

        // ---- per-hand rig built once from the generated data ----
        struct HandData
        {
            const float* pos; const float* nor; const uint8_t* jnt; const float* wgt;
            const uint16_t* idx; const float* rest; const float* ibm;
        };
        const HandData& data(int hand)
        {
            static const HandData d[2] = {
                { md::kLeftPositions, md::kLeftNormals, md::kLeftJoints, md::kLeftWeights,
                  md::kLeftIndices, md::kLeftRestLocal, md::kLeftInverseBind },
                { md::kRightPositions, md::kRightNormals, md::kRightJoints, md::kRightWeights,
                  md::kRightIndices, md::kRightRestLocal, md::kRightInverseBind } };
            return d[hand ? 1 : 0];
        }

        struct Rig
        {
            Mat4 local[kHandJointCount];        // rest, relative to the parent
            Mat4 rest_world[kHandJointCount];
            Mat4 ibm[kHandJointCount];
            float fwd[3];                       // wrist -> fingers
            float pinky[3];                     // thumb side -> pinky side
            float palm[3];                      // out of the palm
            float flex[5][3];                   // flexion axis per finger (model space)
            float thumb_across[3];              // thumb metacarpal swing toward the pinky
            float splay_axis[3];                // pinkyward-positive splay axis
        };

        Mat4 mat_from_quat_t(const float* q /* xyzw */, const float* t)
        {
            const float x = q[0], y = q[1], z = q[2], w = q[3];
            // glTF column-vector rotation; the row-vector matrix is its transpose.
            const float c[3][3] = {
                { 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w) },
                { 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w) },
                { 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y) } };
            Mat4 r = Mat4::identity();
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    r.m[i][j] = c[j][i];
            r.m[3][0] = t[0]; r.m[3][1] = t[1]; r.m[3][2] = t[2];
            return r;
        }

        void joint_pos(const Rig& r, int j, float* o)
        {
            v_set(o, r.rest_world[j].m[3][0], r.rest_world[j].m[3][1], r.rest_world[j].m[3][2]);
        }

        Rig build_rig(int hand)
        {
            const HandData& d = data(hand);
            Rig r;
            for (int j = 0; j < kHandJointCount; ++j)
            {
                const float* q = d.rest + j * 7;
                r.local[j] = mat_from_quat_t(q, q + 4);
                const int p = md::kParent[j];
                r.rest_world[j] = p < 0 ? r.local[j] : r.local[j] * r.rest_world[p];
                for (int a = 0; a < 4; ++a)
                    for (int b = 0; b < 4; ++b)
                        r.ibm[j].m[a][b] = d.ibm[j * 16 + a * 4 + b];
            }

            float wrist[3], mid[3], idx[3], pky[3], thumb[3];
            joint_pos(r, kJointWrist, wrist);
            joint_pos(r, kJointMiddleProximal, mid);
            joint_pos(r, kJointIndexProximal, idx);
            joint_pos(r, hand_joint(4, 1), pky);
            joint_pos(r, kJointThumbTip, thumb);

            v_sub(r.fwd, mid, wrist);
            v_norm(r.fwd);
            v_sub(r.pinky, pky, idx);
            // keep only the part across the hand, square to the fingers
            const float along = v_dot(r.pinky, r.fwd);
            for (int i = 0; i < 3; ++i) r.pinky[i] -= along * r.fwd[i];
            v_norm(r.pinky);

            // The palm is the side the thumb stands on (the generic hand's
            // thumb tip is well palm-ward of the wrist on both hands).
            v_cross(r.palm, r.fwd, r.pinky);
            v_norm(r.palm);
            float to_thumb[3];
            v_sub(to_thumb, thumb, wrist);
            if (v_dot(r.palm, to_thumb) < 0.0f)
                for (int i = 0; i < 3; ++i) r.palm[i] = -r.palm[i];

            // Flexion axis per finger: rotating about cross(d, palm) swings
            // the bone direction d toward the palm.
            for (int f = 1; f < 5; ++f)
            {
                float a[3], b[3], d3[3];
                joint_pos(r, hand_joint(f, 1), a);
                joint_pos(r, hand_joint(f, 2), b);
                v_sub(d3, b, a);
                v_cross(r.flex[f], d3, r.palm);
                v_norm(r.flex[f]);
            }
            // The thumb bends across the palm toward the pinky.
            {
                float a[3], b[3], d3[3];
                joint_pos(r, hand_joint(0, 1), a);
                joint_pos(r, hand_joint(0, 3), b);
                v_sub(d3, b, a);
                v_cross(r.flex[0], d3, r.pinky);
                v_norm(r.flex[0]);
            }
            // Splay and the thumb's swing turn about the palm normal; pick the
            // sign that moves a forward-pointing bone toward the pinky.
            float n[3];
            v_cross(n, r.palm, r.fwd);
            const float sg = v_dot(n, r.pinky) >= 0.0f ? 1.0f : -1.0f;
            for (int i = 0; i < 3; ++i)
                r.splay_axis[i] = r.thumb_across[i] = sg * r.palm[i];
            return r;
        }

        const Rig& rig(int hand)
        {
            static const Rig rigs[2] = { build_rig(0), build_rig(1) };
            return rigs[hand ? 1 : 0];
        }

        // Rotation about a model-space axis, expressed in joint `j`'s rest frame.
        Mat4 local_rot(const Rig& r, int j, const float* model_axis, float theta)
        {
            float a[3];
            xform_dir_inverse(a, model_axis, r.rest_world[j]);
            v_norm(a);
            return rot_axis(a, theta);
        }

        // Posed world matrices from per-joint pre-rotations D (applied in the
        // joint's own rest frame, about its origin): W = D * L * W_parent.
        void fk(const Rig& r, const Mat4* D, Mat4* W)
        {
            for (int j = 0; j < kHandJointCount; ++j)
            {
                const Mat4 l = D[j] * r.local[j];
                const int p = md::kParent[j];
                W[j] = p < 0 ? l : l * W[p];
            }
        }

        // Maximum angle (radians) each joint takes at curl 0.9 (a real fist).
        // Metacarpals are nearly still (the ring and pinky give a little, as
        // a real fist cups the palm).
        const float kMetacarpalFist[5] = { 0.0f, 0.0f, 0.0f, 4.0f * kDeg, 9.0f * kDeg };
        constexpr float kProximalFist = 80.0f * kDeg;
        constexpr float kIntermediateFist = 100.0f * kDeg;
        constexpr float kDistalFist = 65.0f * kDeg;
        // Thumb at curl 0.9: swing across the palm, then bend both joints.
        constexpr float kThumbAcrossFist = 35.0f * kDeg;
        constexpr float kThumbProximalFist = 35.0f * kDeg;
        constexpr float kThumbDistalFist = 55.0f * kDeg;

        // Pinch: aim the thumb chain at the index tip with CCD. Each joint's
        // extra rotation is capped so the thumb stays a plausible thumb.
        void solve_thumb_pinch(const Rig& r, Mat4* D, Mat4* W, float weight)
        {
            const int chain[3] = { 3, 2, 1 };                      // distal, proximal, metacarpal
            const float limit[4] = { 0.0f, 80.0f * kDeg, 70.0f * kDeg, 80.0f * kDeg };
            Mat4 base[4], extra[4];
            for (int j = 1; j < 4; ++j) { base[j] = D[j]; extra[j] = Mat4::identity(); }
            float target[3] = { W[kJointIndexTip].m[3][0], W[kJointIndexTip].m[3][1], W[kJointIndexTip].m[3][2] };

            for (int iter = 0; iter < 24; ++iter)
            {
                for (int ci = 0; ci < 3; ++ci)
                {
                    const int j = chain[ci];
                    float p[3] = { W[j].m[3][0], W[j].m[3][1], W[j].m[3][2] };
                    float e[3] = { W[kJointThumbTip].m[3][0], W[kJointThumbTip].m[3][1], W[kJointThumbTip].m[3][2] };
                    float v1[3], v2[3], ax[3];
                    v_sub(v1, e, p);
                    v_sub(v2, target, p);
                    const float l1 = v_len(v1), l2 = v_len(v2);
                    if (l1 < 1e-6f || l2 < 1e-6f)
                        continue;
                    v_cross(ax, v1, v2);
                    const float sl = v_len(ax);
                    float ang = std::atan2(sl, v_dot(v1, v2));
                    if (sl < 1e-9f || ang < 1e-6f)
                        continue;
                    for (int i = 0; i < 3; ++i) ax[i] /= sl;
                    if (ang > 0.4f) ang = 0.4f;

                    // The axis is in model space, applied after the current pose:
                    // D' = D * P * Rw * P^T with P = L * W_parent.
                    const int par = md::kParent[j];
                    const Mat4 P = r.local[j] * W[par];
                    float al[3];
                    xform_dir_inverse(al, ax, P);
                    v_norm(al);
                    const Mat4 step = rot_axis(al, ang);
                    Mat4 trial = extra[j] * step;
                    float tmp_axis[3] = { 0, 0, 1 };
                    float used = axis_angle_of(trial, tmp_axis);
                    if (used > limit[j])
                    {
                        // take only what is left of the allowance
                        float cur_axis[3] = { 0, 0, 1 };
                        const float cur = axis_angle_of(extra[j], cur_axis);
                        const float room = limit[j] - cur;
                        if (room <= 1e-5f)
                            continue;
                        trial = extra[j] * rot_axis(al, ang * (room / (used - cur + 1e-9f)) * 0.5f);
                        used = axis_angle_of(trial, tmp_axis);
                        if (used > limit[j])
                            continue;
                    }
                    extra[j] = trial;
                    D[j] = base[j] * extra[j];
                    fk(r, D, W);
                }
            }
            // weight < 1 takes part of the way from the curl-only pose
            if (weight < 1.0f)
            {
                for (int j = 1; j < 4; ++j)
                {
                    float axs[3] = { 0, 0, 1 };
                    const float a = axis_angle_of(extra[j], axs);
                    D[j] = base[j] * rot_axis(axs, a * weight);
                }
                fk(r, D, W);
            }
        }
    }

    const HandPose kPosePinch = {
        { 0.519f, 0.545f, 0.142f, 0.069f, 0.000f },
        { -1.5f * kDeg, 0.0f, 4.9f * kDeg, 11.7f * kDeg },
        { 0.069f, 0.029f, 1.209f, 1.0f } };
    const HandPose kPoseRelaxed = {
        { 0.422f, 0.157f, 0.126f, 0.089f, 0.074f },
        { -1.8f * kDeg, 0.0f, 3.0f * kDeg, 8.2f * kDeg },
        { 0.297f, -0.685f, 0.488f, 0.0f } };

    HandPose hand_pose_lerp(const HandPose& a, const HandPose& b, float t)
    {
        HandPose o;
        for (int i = 0; i < 5; ++i) o.curl[i] = a.curl[i] + (b.curl[i] - a.curl[i]) * t;
        for (int i = 0; i < 4; ++i) o.splay[i] = a.splay[i] + (b.splay[i] - a.splay[i]) * t;
        for (int i = 0; i < 4; ++i) o.thumb[i] = a.thumb[i] + (b.thumb[i] - a.thumb[i]) * t;
        return o;
    }

    void hand_pose_joints(int hand, const HandPose& pose, Mat4 out[kHandJointCount])
    {
        const Rig& r = rig(hand);
        Mat4 D[kHandJointCount];
        for (int j = 0; j < kHandJointCount; ++j) D[j] = Mat4::identity();

        // Fingers: curl spread over the joints about the finger's flexion
        // axis; splay turns the proximal joint about the palm normal, after
        // the flexion so the curl happens in the splayed plane.
        for (int f = 1; f < 5; ++f)
        {
            const float s = pose.curl[f] / 0.9f;
            const int meta = hand_joint(f, 0);
            const int prox = hand_joint(f, 1);
            const int inter = hand_joint(f, 2);
            const int dist = hand_joint(f, 3);
            D[meta] = local_rot(r, meta, r.flex[f], kMetacarpalFist[f] * s);
            D[prox] = local_rot(r, prox, r.flex[f], kProximalFist * s)
                    * local_rot(r, prox, r.splay_axis, pose.splay[f - 1]);
            D[inter] = local_rot(r, inter, r.flex[f], kIntermediateFist * s);
            D[dist] = local_rot(r, dist, r.flex[f], kDistalFist * s);
        }
        {
            const float s = pose.curl[0] / 0.9f;
            D[1] = local_rot(r, 1, r.thumb_across, kThumbAcrossFist * s);
            D[2] = local_rot(r, 2, r.flex[0], kThumbProximalFist * s);
            D[3] = local_rot(r, 3, r.flex[0], kThumbDistalFist * s);
        }
        fk(r, D, out);

        if (pose.thumb[3] > 0.0f)
            solve_thumb_pinch(r, D, out, pose.thumb[3] > 1.0f ? 1.0f : pose.thumb[3]);
    }

    void hand_skin(int hand, const Mat4 joints[kHandJointCount], const Mat4& model_to_world,
                   float* out)
    {
        const Rig& r = rig(hand);
        const HandData& d = data(hand);
        Mat4 s[kHandJointCount];
        for (int j = 0; j < kHandJointCount; ++j)
            s[j] = (r.ibm[j] * joints[j]) * model_to_world;

        for (int v = 0; v < md::kVertexCount; ++v)
        {
            float p[3] = { 0, 0, 0 }, n[3] = { 0, 0, 0 };
            for (int k = 0; k < 4; ++k)
            {
                const float w = d.wgt[v * 4 + k];
                if (w <= 0.0f)
                    continue;
                const Mat4& m = s[d.jnt[v * 4 + k]];
                float tp[3], tn[3];
                xform_point(tp, d.pos + v * 3, m);
                xform_dir(tn, d.nor + v * 3, m);
                for (int i = 0; i < 3; ++i) { p[i] += w * tp[i]; n[i] += w * tn[i]; }
            }
            v_norm(n);
            for (int i = 0; i < 3; ++i) { out[v * 6 + i] = p[i]; out[v * 6 + 3 + i] = n[i]; }
        }
    }

    void hand_points(int hand, const Mat4 joints[kHandJointCount], const Mat4& model_to_world,
                     HandPoints* out)
    {
        const Rig& r = rig(hand);
        auto world_of = [&](int j, float* o) {
            const float p[3] = { joints[j].m[3][0], joints[j].m[3][1], joints[j].m[3][2] };
            xform_point(o, p, model_to_world);
        };
        float wrist[3], mid[3];
        world_of(kJointIndexTip, out->index_tip);
        world_of(kJointThumbTip, out->thumb_tip);
        world_of(kJointWrist, wrist);
        world_of(kJointMiddleProximal, mid);
        for (int i = 0; i < 3; ++i)
        {
            out->pinch[i] = 0.5f * (out->index_tip[i] + out->thumb_tip[i]);
            out->palm_centre[i] = 0.5f * (wrist[i] + mid[i]);
        }
        // The palm is rigid with the wrist: carry the rest normal by the
        // wrist's own motion away from its rest frame.
        float nl[3], nm[3];
        xform_dir_inverse(nl, r.palm, r.rest_world[kJointWrist]);
        xform_dir(nm, nl, joints[kJointWrist]);
        xform_dir(out->palm_normal, nm, model_to_world);
        v_norm(out->palm_normal);
    }

    int hand_vertex_count() { return md::kVertexCount; }
    int hand_index_count() { return md::kIndexCount; }
    const uint16_t* hand_indices(int hand) { return data(hand).idx; }
    const float* hand_bind_positions(int hand) { return data(hand).pos; }
    Mat4 hand_inverse_bind(int hand, int joint) { return rig(hand).ibm[joint]; }
    int hand_joint_parent(int joint) { return md::kParent[joint]; }
}
