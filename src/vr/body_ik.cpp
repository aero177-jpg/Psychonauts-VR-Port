#include "body_ik.h"

#include "../common/config.h"
#include "../common/log.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace psyvr
{
    namespace
    {
        // Tuning (hot reload). The hand's line (wrist -> knuckles) is the
        // controller's forward turned this far down about its right axis:
        // a hand round a grip points its knuckles forward and down.
        const float kHandPitchDeg = 20.0f;
        // The grip pose's origin is the palm: the wrist sits this fraction of
        // the wrist -> index knuckle distance behind it, along the hand.
        const float kPalmFraction = 0.55f;
        // Where the elbow bends to, in Raz's frame (x out from his body,
        // y up, z forward): down, out and a little back...
        const float kElbowOut = 0.6f, kElbowDown = 1.0f, kElbowBack = 0.3f;
        // ...blended this much toward the forearm in line with the hand.
        const float kElbowFromHand = 0.6f;
        // The wrist bends at most this far off the forearm's line...
        const float kWristMaxDeg = 40.0f;
        // ...and the hand twists at most this far about it, either way, from
        // where the forearm alone would carry it.
        const float kWristTwistMaxDeg = 80.0f;
        // The shoulder joint turns this fraction of the way toward the
        // target, at most this far.
        const float kShoulderFollow = 0.35f, kShoulderMaxDeg = 25.0f;

        void point_mul(const float p[3], const Mat4& m, float out[3])
        {
            for (int j = 0; j < 3; ++j)
                out[j] = p[0] * m.m[0][j] + p[1] * m.m[1][j] + p[2] * m.m[2][j] + m.m[3][j];
        }

        void dir_mul(const float d[3], const Mat4& m, float out[3])
        {
            for (int j = 0; j < 3; ++j)
                out[j] = d[0] * m.m[0][j] + d[1] * m.m[1][j] + d[2] * m.m[2][j];
        }

        float len3(const float v[3])
        {
            return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        }

        bool norm3(float v[3])
        {
            const float l = len3(v);
            if (!(l > 1e-5f) || !std::isfinite(l))
                return false;
            v[0] /= l;
            v[1] /= l;
            v[2] /= l;
            return true;
        }

        void cross3(const float a[3], const float b[3], float out[3])
        {
            out[0] = a[1] * b[2] - a[2] * b[1];
            out[1] = a[2] * b[0] - a[0] * b[2];
            out[2] = a[0] * b[1] - a[1] * b[0];
        }

        float dot3(const float a[3], const float b[3])
        {
            return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        }

        // An orthonormal frame (rows) from a main direction and a second one
        // made perpendicular to it: rows a, b, a x b.
        bool frame_of(const float along[3], const float across[3], float f[3][3])
        {
            float a[3] = { along[0], along[1], along[2] };
            if (!norm3(a))
                return false;
            float b[3] = { across[0], across[1], across[2] };
            const float d = dot3(a, b);
            for (int k = 0; k < 3; ++k)
                b[k] -= d * a[k];
            if (!norm3(b))
                return false;
            float c[3];
            cross3(a, b, c);
            memcpy(f[0], a, sizeof(a));
            memcpy(f[1], b, sizeof(b));
            memcpy(f[2], c, sizeof(c));
            return true;
        }

        Mat4 about(const Mat4& rot, const float p[3])
        {
            return translation(-p[0], -p[1], -p[2]) * rot * translation(p[0], p[1], p[2]);
        }

        // Why each arm's last solve failed (logged when it changes).
        char g_why[2][256] = {};

        // Room metres (left-handed, +z forward) -> world, through the seat
        // (as god_head_aim): flip z, turn by the seat, scale for a point.
        void room_dir_to_world(const BodyArmsIn& in, const float r[3], float out[3])
        {
            const float v[3] = { r[0], r[1], -r[2] };
            for (int i = 0; i < 3; ++i)
                out[i] = in.seat_rot[i][0] * v[0] + in.seat_rot[i][1] * v[1] + in.seat_rot[i][2] * v[2];
        }

        void room_point_to_world(const BodyArmsIn& in, const float r[3], float out[3])
        {
            const float s = in.units_per_metre * in.seat_scale;
            const float v[3] = { r[0] * s, r[1] * s, -r[2] * s };
            for (int i = 0; i < 3; ++i)
                out[i] = in.seat_pos[i] + in.seat_rot[i][0] * v[0] + in.seat_rot[i][1] * v[1] +
                         in.seat_rot[i][2] * v[2];
        }

        bool solve_arm(const BodyArmsIn& in, int side, const Mat4& world_to_skel, BodyArmOut& out)
        {
            const BodyArmIn& a = in.arm[side];
            if (!a.ok || !a.hand_ok)
            {
                sprintf_s(g_why[side], "%s", !a.ok ? "arm bones missing" : "controller not tracked");
                return false;
            }

            // The controller in Raz's skeleton space.
            float fwd_w[3], up_w[3], grip_w[3];
            room_dir_to_world(in, a.hand_room.m[2], fwd_w);
            room_dir_to_world(in, a.hand_room.m[1], up_w);
            room_point_to_world(in, a.hand_room.m[3], grip_w);
            float fwd[3], up[3], grip[3];
            dir_mul(fwd_w, world_to_skel, fwd);
            dir_mul(up_w, world_to_skel, up);
            point_mul(grip_w, world_to_skel, grip);

            // Where the hand should point: forward, pitched down; across
            // (pinky -> index) toward the controller's top.
            const float p = kHandPitchDeg * 0.01745329f;
            float along_t[3], across_t[3];
            for (int k = 0; k < 3; ++k)
            {
                along_t[k] = fwd[k] * cosf(p) - up[k] * sinf(p);
                across_t[k] = up[k] * cosf(p) + fwd[k] * sinf(p);
            }

            // The hand's own directions now, in the wrist bone's frame.
            const float* W = a.wrist.m[3];
            float along_s[3], across_s[3];
            for (int k = 0; k < 3; ++k)
            {
                along_s[k] = a.hand_pos[k] - W[k];
                across_s[k] = a.index_pos[k] - a.pinky_pos[k];
            }
            const Mat4 wrist_inv = rigid_inverse(a.wrist);
            float along_l[3], across_l[3];
            dir_mul(along_s, wrist_inv, along_l);
            dir_mul(across_s, wrist_inv, across_l);
            float fl[3][3], ft[3][3];
            if (!frame_of(along_l, across_l, fl) || !frame_of(along_t, across_t, ft))
            {
                // The values, for a log (a player's camp: arms still, no reason).
                sprintf_s(g_why[side], 256,
                          "%s: wrist (%.2f %.2f %.2f) hand (%.2f %.2f %.2f) index (%.2f %.2f %.2f) "
                          "pinky (%.2f %.2f %.2f); controller fwd (%.2f %.2f %.2f) up (%.2f %.2f %.2f)",
                          !frame_of(along_l, across_l, fl) ? "hand bones degenerate" : "controller frame degenerate",
                          W[0], W[1], W[2], a.hand_pos[0], a.hand_pos[1], a.hand_pos[2], a.index_pos[0],
                          a.index_pos[1], a.index_pos[2], a.pinky_pos[0], a.pinky_pos[1], a.pinky_pos[2], fwd[0],
                          fwd[1], fwd[2], up[0], up[1], up[2]);
                return false;
            }
            // v_local * R = v_target for the frame's rows: R = fl^T * ft.
            auto rotation_to = [&fl](const float t[3][3]) {
                Mat4 r = Mat4::identity();
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                        r.m[i][j] = fl[0][i] * t[0][j] + fl[1][i] * t[1][j] + fl[2][i] * t[2][j];
                return r;
            };

            // The wrist behind the palm (the grip's origin).
            float knuckle[3];
            for (int k = 0; k < 3; ++k)
                knuckle[k] = a.index_pos[k] - W[k];
            const float hs = in.hand_scale > 0.0f ? in.hand_scale : 1.0f;
            const float palm = len3(knuckle) * kPalmFraction * hs;
            float target[3];
            for (int k = 0; k < 3; ++k)
                target[k] = grip[k] - ft[0][k] * palm;

            if (in.mode == 1)
            {
                // Hands only: the wrist straight at the target, scaled about
                // it; the whole arm (upper arm and forearm) folded into the
                // new wrist. With the rest of the body folded to one point
                // too (the shim), every blended sleeve vertex lies on a line
                // between two fold points, so no triangle shows.
                Mat4 N = rotation_to(ft);
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                        N.m[i][j] *= hs;
                N.m[3][0] = target[0];
                N.m[3][1] = target[1];
                N.m[3][2] = target[2];
                N.m[3][3] = 1.0f;
                out.hand = wrist_inv * N;
                out.upper = out.fore = out.shoulder = Mat4::identity();
                out.fold = true;
                memcpy(out.upper_point, target, sizeof(out.upper_point));
                memcpy(out.fore_point, target, sizeof(out.fore_point));
                return true;
            }
            out.fold = false;

            // Whole arm. The animated joints, and the bone lengths.
            const float* S0 = a.upper.m[3];
            const float* E0 = a.fore.m[3];
            float l1v[3], l2v[3];
            for (int k = 0; k < 3; ++k)
            {
                l1v[k] = E0[k] - S0[k];
                l2v[k] = W[k] - E0[k];
            }
            const float l1 = len3(l1v), l2 = len3(l2v);

            // The shoulder swings part of the way toward the target (reach,
            // shrug), at most kShoulderMaxDeg.
            Mat4 Sh = Mat4::identity();
            if (a.shoulder_ok)
            {
                const float* P = a.shoulder.m[3];
                float from[3], to[3];
                for (int k = 0; k < 3; ++k)
                {
                    from[k] = S0[k] - P[k];
                    to[k] = target[k] - P[k];
                }
                if (norm3(from) && norm3(to))
                {
                    const float ang = acosf(fminf(fmaxf(dot3(from, to), -1.0f), 1.0f));
                    float frac = kShoulderFollow;
                    const float max_r = kShoulderMaxDeg * 0.01745329f;
                    if (ang * frac > max_r)
                        frac = max_r / ang;
                    if (ang > 1e-4f)
                        Sh = about(rotation_fraction(rotation_between(from, to), frac), P);
                }
            }
            out.shoulder = Sh;
            float S[3], E[3], Wr[3];
            point_mul(S0, Sh, S);
            point_mul(E0, Sh, E);
            point_mul(W, Sh, Wr);

            // Two-bone solve. The bend: a blend of a resting elbow (down, out
            // from the body, a little back) and the forearm in line with the
            // hand, so the wrist need not bend far.
            const float out_x = side == 0 ? 1.0f : -1.0f;      // his left is +x
            float hint[3] = { out_x * kElbowOut, -kElbowDown, -kElbowBack };
            norm3(hint);
            float inline_e[3];
            for (int k = 0; k < 3; ++k)
                inline_e[k] = target[k] - ft[0][k] * l2 - S[k];
            if (norm3(inline_e))
            {
                for (int k = 0; k < 3; ++k)
                    hint[k] = hint[k] * (1.0f - kElbowFromHand) + inline_e[k] * kElbowFromHand;
                norm3(hint);
            }
            float fake_e[3], fake_w[3];
            for (int k = 0; k < 3; ++k)
            {
                fake_e[k] = S[k] + hint[k] * l1;
                fake_w[k] = fake_e[k] + hint[k] * l2;
            }
            float E2[3], W2[3];
            if (!solve_two_bone_arm(S, fake_e, fake_w, target, E2, W2))
            {
                sprintf_s(g_why[side], "%s", "no two-bone solution");
                return false;
            }

            float from[3], to[3];
            for (int k = 0; k < 3; ++k)
            {
                from[k] = E[k] - S[k];
                to[k] = E2[k] - S[k];
            }
            const Mat4 U = about(rotation_between(from, to), S);
            out.upper = Sh * U;
            float W1[3];
            point_mul(Wr, U, W1);
            for (int k = 0; k < 3; ++k)
            {
                from[k] = W1[k] - E2[k];
                to[k] = W2[k] - E2[k];
            }
            out.fore = out.upper * about(rotation_between(from, to), E2);

            // The wrist bends at most kWristMaxDeg off the forearm's line:
            // past it the hand turns back toward the forearm.
            float fd[3] = { W2[0] - E2[0], W2[1] - E2[1], W2[2] - E2[2] };
            if (norm3(fd))
            {
                const float ang = acosf(fminf(fmaxf(dot3(ft[0], fd), -1.0f), 1.0f));
                const float max_r = kWristMaxDeg * 0.01745329f;
                if (ang > max_r)
                {
                    const Mat4 part = rotation_fraction(rotation_between(ft[0], fd), 1.0f - max_r / ang);
                    for (int r = 0; r < 3; ++r)
                    {
                        float t[3];
                        dir_mul(ft[r], part, t);
                        memcpy(ft[r], t, sizeof(t));
                    }
                }
            }

            // The twist: the animated hand carried along by the forearm's
            // move is the untwisted one.
            float along_n[3], across_n[3];
            dir_mul(along_s, out.fore, along_n);
            dir_mul(across_s, out.fore, across_n);
            if (norm3(along_n) && norm3(across_n))
            {
                const Mat4 onto = rotation_between(along_n, ft[0]);
                float neutral[3];
                dir_mul(across_n, onto, neutral);
                limit_twist(ft[0], neutral, kWristTwistMaxDeg * 0.01745329f, ft[1], ft[2]);
            }

            // The hand: the wrist's new matrix (at the solved wrist), as a
            // move from its animated one.
            Mat4 N = rotation_to(ft);
            N.m[3][0] = W2[0];
            N.m[3][1] = W2[1];
            N.m[3][2] = W2[2];
            N.m[3][3] = 1.0f;
            out.hand = wrist_inv * N;
            return true;
        }
    }

    namespace
    {
        // The drawn body's heading (radians, atan2(x, z) of its forward, world)
        // and whether it is catching up with the head.
        float g_body_yaw = 0.0f;
        bool g_have_yaw = false;
        bool g_turning = false;
    }

    void body_pose(const BodyPoseIn& world_in, BodyPoseOut& out)
    {
        // Worked out in the seats' frame (BodyPoseIn::grav: local -> world,
        // columns): the seat and Raz's matrix turned into it. The move is in
        // his skeleton's space (skel * move * W), the same in any frame.
        BodyPoseIn in = world_in;
        const float (*g)[3] = world_in.grav;
        for (int i = 0; i < 3; ++i)
        {
            in.seat_pos[i] = g[0][i] * world_in.seat_pos[0] + g[1][i] * world_in.seat_pos[1] +
                             g[2][i] * world_in.seat_pos[2];
            for (int j = 0; j < 3; ++j)
                in.seat_rot[i][j] = g[0][i] * world_in.seat_rot[0][j] + g[1][i] * world_in.seat_rot[1][j] +
                                    g[2][i] * world_in.seat_rot[2][j];
        }
        // Row vectors: local = world * G (G^T on a column vector).
        Mat4 to_local = Mat4::identity();
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                to_local.m[i][j] = g[i][j];
        in.raz_world = world_in.raz_world * to_local;
        out.ok = false;
        out.move = Mat4::identity();
        out.turn = 0.0f;
        if (!in.head_ok)
            return;
        const Config& c = config();
        // The head in the world, as the eyes are placed (room -> seat -> world).
        BodyArmsIn r{};
        memcpy(r.seat_pos, in.seat_pos, sizeof(r.seat_pos));
        memcpy(r.seat_rot, in.seat_rot, sizeof(r.seat_rot));
        r.seat_scale = in.seat_scale;
        r.units_per_metre = in.units_per_metre;
        float head[3], f[3], u[3];
        room_point_to_world(r, in.head_room.m[3], head);
        room_dir_to_world(r, in.head_room.m[2], f);
        room_dir_to_world(r, in.head_room.m[1], u);
        // Its heading, steadied near vertical by the up vector (god_head_aim).
        const float w = f[1] * fabsf(f[1]);
        const float hx = f[0] - w * u[0], hz = f[2] - w * u[2];
        if (hx * hx + hz * hz < 1e-8f)
            return;
        const float target = atan2f(hx, hz);
        if (in.restart || !g_have_yaw)
        {
            g_body_yaw = target;
            g_have_yaw = true;
            g_turning = false;
        }
        const float diff = wrap_pi(target - g_body_yaw);
        if (fabsf(diff) > c.body_turn_deadzone * 0.01745329f)
            g_turning = true;
        if (g_turning)
        {
            const float k = c.body_turn_seconds > 0.0f && in.dt > 0.0f ? 1.0f - expf(-in.dt / c.body_turn_seconds) : 1.0f;
            g_body_yaw = wrap_pi(g_body_yaw + diff * k);
            if (fabsf(wrap_pi(target - g_body_yaw)) < 2.0f * 0.01745329f)
                g_turning = false;
        }

        // Raz's own heading, and the turn from it to the body's (about y; a
        // row vector's (x, z) turned by a: x' = x cos a + z sin a,
        // z' = z cos a - x sin a, so atan2(x, z) grows by a).
        const Mat4& W = in.raz_world;
        const float rx = W.m[2][0], rz = W.m[2][2];
        if (rx * rx + rz * rz < 1e-8f)
            return;
        const float a = wrap_pi(g_body_yaw - atan2f(rx, rz));
        out.turn = a;
        Mat4 turn = Mat4::identity();
        turn.m[0][0] = cosf(a);
        turn.m[0][2] = -sinf(a);
        turn.m[2][0] = sinf(a);
        turn.m[2][2] = cosf(a);

        // Where the body should stand: under the head, its eye point
        // eye_forward ahead of the neck, so the feet are that far behind;
        // the height stays the game's. Without [body] follow_lean the eye
        // point is the seat's (Raz's place) and leaning moves only the eyes.
        Mat4 placed = Mat4::identity();
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j)
                placed.m[i][j] = W.m[i][0] * turn.m[0][j] + W.m[i][1] * turn.m[1][j] + W.m[i][2] * turn.m[2][j];
        const float bx = sinf(g_body_yaw), bz = cosf(g_body_yaw);
        const float ex = c.body_follow_lean ? head[0] : in.seat_pos[0];
        const float ez = c.body_follow_lean ? head[2] : in.seat_pos[2];
        placed.m[3][0] = ex - bx * c.body_eye_forward;
        placed.m[3][1] = W.m[3][1];
        placed.m[3][2] = ez - bz * c.body_eye_forward;
        placed.m[3][3] = 1.0f;
        // skel * move * W = skel * placed.
        out.move = placed * rigid_inverse(W);
        out.ok = true;
    }

    void body_arms(const BodyArmsIn& in, BodyArmsOut& out)
    {
        const Mat4 world_to_skel = rigid_inverse(in.raz_world);
        for (int side = 0; side < 2; ++side)
        {
            BodyArmOut& o = out.arm[side];
            o.ok = solve_arm(in, side, world_to_skel, o);
            if (!o.ok)
            {
                o.upper = o.fore = o.hand = o.shoulder = Mat4::identity();
                o.fold = false;
            }
        }
        static bool told[2] = {};
        static unsigned why_told[2] = {};
        for (int side = 0; side < 2; ++side)
        {
            // The reason when its kind (up to the ':') changes, at most 20 times.
            if (out.arm[side].ok)
            {
                why_told[side] = 0;
                continue;
            }
            unsigned h = 2166136261u;
            for (const char* p = g_why[side]; *p && *p != ':'; ++p)
                h = (h ^ (unsigned char)*p) * 16777619u;
            static unsigned count = 0;
            if (h != why_told[side] && count < 20)
            {
                why_told[side] = h;
                ++count;
                log("body: %s arm not solved: %s", side == 0 ? "left" : "right", g_why[side]);
            }
        }
        for (int side = 0; side < 2; ++side)
            if (out.arm[side].ok != told[side])
            {
                told[side] = out.arm[side].ok;
                log("body: %s %s", side == 0 ? "left" : "right",
                    told[side] ? (in.mode == 1 ? "hand follows its controller (arm folded)" : "arm follows its controller")
                               : "arm animated (no controller or no solution)");
            }
    }
}
