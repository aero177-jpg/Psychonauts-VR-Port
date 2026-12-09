#include "god_frame.h"

#include "../common/config.h"
#include "../common/log.h"

#include <windows.h>

#include <cmath>
#include <cstring>

namespace psyvr
{
    namespace
    {
        // [god] aim_with_head: the chase update sets the camera's quaternion
        // (+0x20) itself (4CAEF0's look-at FUN_004D1800 is not run for it),
        // so one along the head's gaze from the seat makes the game cull
        // (and draw) for where you look. The cull field of view (+0x30, Lua
        // units) is held at the headset's view plus this on every side: the
        // game's frustum test drops things at its very edge, and [vr]
        // cull_fov_degrees = 110 left a Quest 3 (54 deg down) 1 deg of room
        // at the bottom.
        const float kCullMargin = 10.0f * 0.01745329f;

        void add_write(GodFrameOut& out, unsigned offset, const void* data, unsigned size)
        {
            if (out.write_count >= kGodMaxWrites || size == 0 || size > sizeof(out.writes[0].bytes) ||
                offset + size > kGodWriteSpan)
                return;
            GodWrite& w = out.writes[out.write_count++];
            w.offset = offset;
            w.size = size;
            memcpy(w.bytes, data, size);
        }

        bool read_bytes(const char* camera, unsigned offset, void* out, unsigned size)
        {
            __try
            {
                memcpy(out, camera + offset, size);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // The right stick clicked in (Underworld's board gesture, user
        // 2026-11-15), for the session: Raz's size, e-folds a second at full
        // stick; the seat's height, table metres a second; the classic view's
        // height under horizon lock, metres a second, and its range.
        const float kSizeSpeed = 0.7f;
        const float kLiftSpeed = 0.3f;
        const float kLevelLiftSpeed = 0.8f;
        const float kLevelLiftDown = 1.0f, kLevelLiftUp = 2.0f;

        float shaped(float a)
        {
            a = fabsf(a) < 0.2f ? 0.0f : (a - (a > 0.0f ? 0.2f : -0.2f)) / 0.8f;
            return fminf(fmaxf(a, -1.0f), 1.0f);
        }

        // The settings, with the session's size and lift from the stick
        // (kept within the overlay's ranges).
        GodOptions god_options(const GodSeatState& seat)
        {
            const Config& c = config();
            GodOptions o;
            o.raz_height_cm = fminf(fmaxf(c.god_raz_height_cm * seat.size, 1.0f), 125.0f);
            o.distance = c.god_distance;
            o.height = fminf(fmaxf(c.god_height + seat.lift, -1.0f), 5.0f);
            o.leash = c.god_leash;
            o.leash_height = c.god_leash_height;
            o.world_scale = c.world_scale;
            return o;
        }

        // The right stick: x turns the seat round Raz, y zooms (up = nearer).
        // Clicked in: x = Raz's size (right = bigger), y = the seat's height
        // (up = higher); just let go, neither (the click nudges the stick).
        float stick(const GodFrameIn& in, float dt, GodSeatState& seat)
        {
            if (!in.pad_ok)
                return 0.0f;
            const float rx = shaped(in.stick_x), ry = shaped(in.stick_y);
            if (in.stick_clicked)
            {
                const float hc = config().god_raz_height_cm;
                const float lo = hc > 0.0f ? 1.0f / hc : 1.0f, hi = hc > 0.0f ? 125.0f / hc : 1.0f;
                seat.size = fminf(fmaxf(seat.size * expf(rx * kSizeSpeed * dt), lo), hi);
                const float h = config().god_height;
                seat.lift = fminf(fmaxf(seat.lift + ry * kLiftSpeed * dt, -1.0f - h), 5.0f - h);
                return 0.0f;
            }
            if (in.stick_settling)
                return 0.0f;
            seat.zoom = fminf(fmaxf(seat.zoom * expf(-ry * 1.0f * dt), 0.25f), 4.0f);
            // Right turns the view right: the seat moves to its left.
            return -rx * config().god_turn_speed * 0.01745329f * dt;
        }
    }

    namespace
    {
        // The game camera's heading, level (camera -> world, looking down -Z,
        // +Y up). Looking straight down or up keeps the last heading (in
        // seat.away; seat.have stays false, it is god mode's).
        void level_rot(const float cam_rot[3][3], GodSeatState& seat, float rot[3][3])
        {
            // Forward = R * (0, 0, -1) = -(third column).
            float hx = -cam_rot[0][2], hz = -cam_rot[2][2];
            const float h = sqrtf(hx * hx + hz * hz);
            if (h > 1e-3f)
            {
                seat.away[0] = hx / h;
                seat.away[1] = 0.0f;
                seat.away[2] = hz / h;
            }
            hx = seat.away[0];
            hz = seat.away[2];
            // Columns X = Y x Z, Y = up, Z = -forward.
            const float r[3][3] = { { -hz, 0.0f, -hx }, { 0.0f, 1.0f, 0.0f }, { hx, 0.0f, -hz } };
            memcpy(rot, r, sizeof(r));
        }

        // Classic view under horizon lock: the seat is the game camera's own
        // position, turned to its yaw only, life size.
        void level_seat(const GodFrameIn& in, GodSeatState& seat, GodFrameOut& out)
        {
            level_rot(in.cam_rot, seat, out.rot);
            memcpy(out.pos, in.cam_pos, sizeof(out.pos));
            // The right stick clicked in and pushed up / down raises or
            // lowers the view (its x is the camera's distance, game_psy.cpp).
            if (in.pad_ok && in.stick_clicked)
            {
                const float step = in.dt_ms > 0.0f && in.dt_ms < 100.0f ? in.dt_ms * 0.001f : 0.0f;
                seat.level_lift = fminf(fmaxf(seat.level_lift + shaped(in.stick_y) * kLevelLiftSpeed * step,
                                              -kLevelLiftDown), kLevelLiftUp);
            }
            out.pos[1] += seat.level_lift * config().world_scale;
            out.scale = 1.0f;
            seat.have = false;
        }

        // First person in Raz's body (kGodViewBody). The seat is latched to
        // his body, not to his animated head (as the Legend mod's: following
        // the head bone made idle and walk clips sway the view): his origin,
        // [body] eye_height up, the world [body] world_scale times smaller.
        // The drawn body is placed under the head by the shim (body_pose,
        // with its eye_forward), so the seat has no forward offset.
        const float kBodyCameraBack = 150.0f;

        // [body] raz_height: the eyes in his head, the world scale lowered by
        // the same ratio, so eye height over scale (how tall you feel) stays.
        float body_eye_height_now()
        {
            return config().body_raz_height ? kRazEyeHeight : config().body_eye_height;
        }

        float body_scale_now()
        {
            const float eye = config().body_eye_height;
            return config().body_raz_height && eye > 1.0f ? config().body_scale * kRazEyeHeight / eye
                                                          : config().body_scale;
        }

        // Camera -> world for a level heading (hx, hz): columns X = Y x Z,
        // Y = up, Z = -forward (as level_rot).
        void heading_rot(float hx, float hz, float rot[3][3])
        {
            const float r[3][3] = { { -hz, 0.0f, -hx }, { 0.0f, 1.0f, 0.0f }, { hx, 0.0f, -hz } };
            memcpy(rot, r, sizeof(r));
        }

        void body_seat(const GodFrameIn& in, GodSeatState& seat, GodFrameOut& out)
        {
            float fx = 0.0f, fz = 1.0f;
            if (in.raz_fwd_ok)
            {
                const float h = sqrtf(in.raz_fwd[0] * in.raz_fwd[0] + in.raz_fwd[2] * in.raz_fwd[2]);
                if (h > 1e-3f)
                {
                    fx = in.raz_fwd[0] / h;
                    fz = in.raz_fwd[2] / h;
                }
            }
            // On entry and on a view reset the view faces where Raz does.
            if (!seat.body_have || in.reset)
            {
                seat.body_heading[0] = fx;
                seat.body_heading[1] = 0.0f;
                seat.body_heading[2] = fz;
                seat.body_have = true;
                log("god: body view: eyes %.0f up, world x%.2f smaller%s; heading %.2f %.2f",
                    body_eye_height_now(), body_scale_now(), config().body_raz_height ? " (Raz's height)" : "",
                    fx, fz);
            }
            // The right stick turns (right = to the right), smoothly.
            const float step = in.dt_ms > 0.0f && in.dt_ms < 100.0f ? in.dt_ms * 0.001f : 0.0f;
            if (in.pad_ok && !in.stick_clicked && !in.stick_settling)
            {
                const float a = shaped(in.stick_x) * config().god_turn_speed * 0.01745329f * step;
                if (a != 0.0f)
                {
                    const float hx = seat.body_heading[0], hz = seat.body_heading[2];
                    const float rx = -hz, rz = hx;      // the view's right (X column)
                    float nx = hx * cosf(a) + rx * sinf(a), nz = hz * cosf(a) + rz * sinf(a);
                    const float n = sqrtf(nx * nx + nz * nz);
                    if (n > 1e-3f)
                    {
                        seat.body_heading[0] = nx / n;
                        seat.body_heading[2] = nz / n;
                    }
                }
            }
            heading_rot(seat.body_heading[0], seat.body_heading[2], out.rot);
            out.pos[0] = in.raz[0];
            out.pos[1] = in.raz[1] + body_eye_height_now();
            out.pos[2] = in.raz[2];
            out.scale = body_scale_now();
            seat.have = false;
        }

        // A plain view: what the draws show without a seat (the game camera,
        // levelled under horizon lock as update_horizon_lock does), so a
        // glide ends exactly where the plain path takes over.
        void plain_view(const GodFrameIn& in, GodSeatState& seat, GodFrameOut& out)
        {
            memcpy(out.pos, in.cam_pos, sizeof(out.pos));
            if (in.lock)
                level_rot(in.cam_rot, seat, out.rot);
            else
                memcpy(out.rot, in.cam_rot, sizeof(out.rot));
            out.scale = 1.0f;
            seat.have = false;
        }

        // The game camera onto the seat so it culls for the headset: at the
        // seat (aim_with_head off) or at the head on it, turned along the
        // gaze, with a cull field of view wide enough for the eyes.
        // `level`: the level seat or first person under horizon lock, which
        // always aim (else the stick's pitch, hidden by the lock, would
        // still steer the culling).
        void m3_mul(const float a[3][3], const float b[3][3], float o[3][3]);
        void m3_tmul(const float a[3][3], const float b[3][3], float o[3][3]);
        void m3_vec(const float a[3][3], const float v[3], float o[3]);
        void m3_tvec(const float a[3][3], const float v[3], float o[3]);

        // Unit quaternion x, y, z, w of a rotation (columns), as
        // god_quat_to_rot reads it.
        void rot_to_quat(const float r[3][3], float q[4])
        {
            const float tr = r[0][0] + r[1][1] + r[2][2];
            if (tr > 0.0f)
            {
                const float s = sqrtf(tr + 1.0f) * 2.0f;
                q[3] = 0.25f * s;
                q[0] = (r[2][1] - r[1][2]) / s;
                q[1] = (r[0][2] - r[2][0]) / s;
                q[2] = (r[1][0] - r[0][1]) / s;
            }
            else if (r[0][0] > r[1][1] && r[0][0] > r[2][2])
            {
                const float s = sqrtf(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2.0f;
                q[3] = (r[2][1] - r[1][2]) / s;
                q[0] = 0.25f * s;
                q[1] = (r[0][1] + r[1][0]) / s;
                q[2] = (r[0][2] + r[2][0]) / s;
            }
            else if (r[1][1] > r[2][2])
            {
                const float s = sqrtf(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2.0f;
                q[3] = (r[0][2] - r[2][0]) / s;
                q[0] = (r[0][1] + r[1][0]) / s;
                q[1] = 0.25f * s;
                q[2] = (r[1][2] + r[2][1]) / s;
            }
            else
            {
                const float s = sqrtf(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2.0f;
                q[3] = (r[1][0] - r[0][1]) / s;
                q[0] = (r[0][2] + r[2][0]) / s;
                q[1] = (r[1][2] + r[2][1]) / s;
                q[2] = 0.25f * s;
            }
        }

        // `grav`: the seats' frame (update_gravity). The camera is aimed in
        // it, its up on Raz's up, and turned back to the world: the game
        // turns the left stick into a walk direction from this camera, and
        // one built with world up (rolled against Raz's gravity, its pitch
        // capped against world vertical) walked him sideways or in circles
        // on walls (user, headset, 2026-11-30).
        void camera_writes(const GodFrameIn& in, GodFrameOut& out, bool level, const float grav[3][3])
        {
            if (!level && !config().god_steer_camera)
                return;
            // With aim_with_head the camera sits at the head (on the seat) and is
            // turned along its gaze; else at the seat. The level seat always aims:
            // that is its point.
            float at[3] = { out.pos[0], out.pos[1], out.pos[2] };
            if (!level && !config().god_aim_with_head)
            {
                add_write(out, 0x08, at, 12);
                return;
            }
            float fwd[3] = { 0.0f, 0.0f, 1.0f }, up[3] = { 0.0f, 1.0f, 0.0f }, hp[3] = { 0.0f, 0.0f, 0.0f };
            if (in.head_ok)
                for (int k = 0; k < 3; ++k)
                {
                    fwd[k] = in.head.m[2][k];
                    up[k] = in.head.m[1][k];
                    hp[k] = in.head.m[3][k];
                }
            // Aimed at the middle of the eyes' view (headsets see further down
            // than up), wide enough for all of it.
            float cull_fov = 0.0f;
            if (in.fov_ok)
            {
                const float t = god_cull_pitch_offset(in.fov_up, in.fov_down);
                const float c = cosf(t), sn = sinf(t);
                for (int k = 0; k < 3; ++k)
                {
                    const float f = fwd[k], u = up[k];
                    fwd[k] = c * f + sn * u;
                    up[k] = c * u - sn * f;
                }
                int wh[2] = {};
                // 4CAEF0: width 640 means 4:3, else width / height.
                const float aspect = !read_bytes(in.camera, 0x40, wh, 8) ? 0.0f
                                     : wh[0] == 640                       ? 4.0f / 3.0f
                                     : wh[1] > 0                          ? (float)wh[0] / (float)wh[1]
                                                                          : 0.0f;
                if (aspect > 0.1f)
                    cull_fov = god_cull_fov_lua(in.fov_up, in.fov_down, in.fov_side, kCullMargin, aspect);
            }
            // 89 deg pitch at most; 1000 units of reach.
            float aim_target[3], aim_quat[4], lpos[3], lrot[3][3], at_l[3], rl[3][3], rw[3][3];
            m3_tvec(grav, out.pos, lpos);
            m3_tmul(grav, out.rot, lrot);
            god_head_aim(lpos, lrot, fwd, up, hp, config().world_scale * out.scale, 1.5533f, 1000.0f, at_l,
                         aim_target);
            god_look_quat(at_l, aim_target, aim_quat);
            god_quat_to_rot(aim_quat, rl);
            m3_mul(grav, rl, rw);
            rot_to_quat(rw, aim_quat);
            m3_vec(grav, at_l, at);
            add_write(out, 0x08, at, 12);
            add_write(out, 0x20, aim_quat, 16);
            float fov = 0.0f;
            if (cull_fov > 0.0f && read_bytes(in.camera, 0x30, &fov, 4) && fov > 1.0f && fov < cull_fov)
                add_write(out, 0x30, &cull_fov, 4);
        }

        // The view switch's glide ([controls] view_transition_seconds; as
        // the Underworld mod's): a change of view (god, classic, first
        // person) starts from what the eyes were shown last frame and eases
        // to the new view's live pose, so it follows Raz meanwhile. A switch
        // in the middle of a glide starts from where it is.
        void glide(const GodFrameIn& in, GodSeatState& seat, GodFrameOut& out)
        {
            const int kind = in.view * 2 + (in.first_person ? 1 : 0);
            const float secs = config().controls.view_transition_seconds;
            if (seat.view_kind >= 0 && kind != seat.view_kind)
            {
                if (secs > 0.0f)
                {
                    memcpy(seat.from_pos, seat.last_pos, sizeof(seat.from_pos));
                    memcpy(seat.from_rot, seat.last_rot, sizeof(seat.from_rot));
                    seat.from_scale = seat.last_scale;
                    seat.glide = 0.0f;
                }
                log("god: view %d%s -> %d%s, %s", seat.view_kind / 2, (seat.view_kind & 1) ? " (first person)" : "",
                    in.view, in.first_person ? " (first person)" : "", secs > 0.0f ? "glide" : "cut");
            }
            // A view reset glides too, from what the eyes were shown.
            if (in.reset && seat.view_kind >= 0 && kind == seat.view_kind && secs > 0.0f)
            {
                memcpy(seat.from_pos, seat.last_pos, sizeof(seat.from_pos));
                memcpy(seat.from_rot, seat.last_rot, sizeof(seat.from_rot));
                seat.from_scale = seat.last_scale;
                seat.glide = 0.0f;
            }
            seat.view_kind = kind;
            if (seat.glide < 1.0f)
            {
                const float dt = in.real_dt > 0.0f && in.real_dt < 0.1f ? in.real_dt : 0.0f;
                seat.glide = secs > 0.0f ? fminf(seat.glide + dt / secs, 1.0f) : 1.0f;
                if (seat.glide < 1.0f)
                {
                    float p[3], r[3][3], sc;
                    god_view_blend(seat.from_pos, seat.from_rot, seat.from_scale, out.pos, out.rot, out.scale,
                                   god_smoothstep(seat.glide), p, r, &sc);
                    memcpy(out.pos, p, sizeof(p));
                    memcpy(out.rot, r, sizeof(r));
                    out.scale = sc;
                    out.seat = true;
                }
            }
            memcpy(seat.last_pos, out.pos, sizeof(seat.last_pos));
            memcpy(seat.last_rot, out.rot, sizeof(seat.last_rot));
            seat.last_scale = out.scale;
        }

        // The seats' frame (GodSeatState::grav). Levels with their own
        // gravity (Sasha's Shooting Gallery, the Milkman Conspiracy) let Raz
        // stand on walls; the game's camera rolls with him so he stands up on
        // screen, and horizon lock is off there (auto). The seats (god mode,
        // the body view, the level seat) are built with +Y up, so they are
        // built in this frame instead, its Y on Raz's up, and turned back to
        // the world. Its Y follows the target (update_gravity) by the
        // shortest turn, so it never flips, and a turn of the frame turns the
        // seat's centre about Raz with it (the seat state is local).
        const float kGravFilterSeconds = 0.10f;     // Raz's up, low-passed
        const float kGravSpringSeconds = 0.15f;     // the frame after it
        const float kGravJumpCos = 0.906f;          // 25 deg in one frame: a jump

        void m3_mul(const float a[3][3], const float b[3][3], float o[3][3])
        {
            float t[3][3];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    t[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
            memcpy(o, t, sizeof(t));
        }

        // a^T b
        void m3_tmul(const float a[3][3], const float b[3][3], float o[3][3])
        {
            float t[3][3];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    t[i][j] = a[0][i] * b[0][j] + a[1][i] * b[1][j] + a[2][i] * b[2][j];
            memcpy(o, t, sizeof(t));
        }

        void m3_vec(const float a[3][3], const float v[3], float o[3])
        {
            float t[3];
            for (int i = 0; i < 3; ++i)
                t[i] = a[i][0] * v[0] + a[i][1] * v[1] + a[i][2] * v[2];
            memcpy(o, t, sizeof(t));
        }

        // a^T v
        void m3_tvec(const float a[3][3], const float v[3], float o[3])
        {
            float t[3];
            for (int i = 0; i < 3; ++i)
                t[i] = a[0][i] * v[0] + a[1][i] * v[1] + a[2][i] * v[2];
            memcpy(o, t, sizeof(t));
        }

        bool normalize3(float v[3])
        {
            const float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (!(n > 1e-6f))
                return false;
            for (int k = 0; k < 3; ++k)
                v[k] /= n;
            return true;
        }

        // Columns orthonormal again, keeping Y (the up) and the heading.
        void m3_orthonormalize(float g[3][3])
        {
            float y[3] = { g[0][1], g[1][1], g[2][1] }, z[3] = { g[0][2], g[1][2], g[2][2] };
            if (!normalize3(y))
                return;
            const float d = z[0] * y[0] + z[1] * y[1] + z[2] * y[2];
            for (int k = 0; k < 3; ++k)
                z[k] -= d * y[k];
            if (!normalize3(z))
                return;
            const float x[3] = { y[1] * z[2] - y[2] * z[1], y[2] * z[0] - y[0] * z[2], y[0] * z[1] - y[1] * z[0] };
            for (int k = 0; k < 3; ++k)
            {
                g[k][0] = x[k];
                g[k][1] = y[k];
                g[k][2] = z[k];
            }
        }

        // The shortest turn taking unit u to unit t, as axis times angle;
        // straight opposite turns about the frame's own X.
        void rotvec_between(const float u[3], const float t[3], const float g[3][3], float out[3])
        {
            const float c = fminf(fmaxf(u[0] * t[0] + u[1] * t[1] + u[2] * t[2], -1.0f), 1.0f);
            const float angle = acosf(c);
            float axis[3] = { u[1] * t[2] - u[2] * t[1], u[2] * t[0] - u[0] * t[2], u[0] * t[1] - u[1] * t[0] };
            if (angle < 1e-6f)
            {
                out[0] = out[1] = out[2] = 0.0f;
                return;
            }
            if (!normalize3(axis))
            {
                axis[0] = g[0][0];
                axis[1] = g[1][0];
                axis[2] = g[2][0];
            }
            for (int i = 0; i < 3; ++i)
                out[i] = axis[i] * angle;
        }

        // Moves seat.grav's Y toward the target up; true if it turned, with
        // the world turn in `d`.
        bool update_gravity(const GodFrameIn& in, GodSeatState& seat, float d[3][3])
        {
            float t[3] = { 0.0f, 1.0f, 0.0f };
            if (in.gravity && in.raz_up_ok)
            {
                float u[3] = { in.raz_up[0], in.raz_up[1], in.raz_up[2] };
                if (normalize3(u))
                    memcpy(t, u, sizeof(t));
            }
            const bool tilted = t[1] < 0.9986f;     // 3 deg
            if (tilted != seat.grav_tilted)
            {
                seat.grav_tilted = tilted;
                log("god: seats' up %s (Raz's up %.2f %.2f %.2f)", tilted ? "follows Raz" : "is world up", t[0], t[1], t[2]);
            }
            const float u[3] = { seat.grav[0][1], seat.grav[1][1], seat.grav[2][1] };
            const float dt = in.real_dt > 0.0f && in.real_dt < 0.1f ? in.real_dt : 0.0f;
            // Raz's up is noisy (the Milkman's road, trace 2026-12-08: while
            // walking or strafing it rocks back and forth several times
            // more than it turns), turns steadily along curves (up to about
            // 30 deg/s) and jumps where he is moved (a door, a respawn: 55
            // deg in one frame). A jump or a cut (no view last frame) goes
            // there at once; otherwise the target is filtered
            // (kGravFilterSeconds) and the frame follows it on a critically
            // damped spring (kGravSpringSeconds), so it starts and stops
            // gently instead of nudging with every step.
            static bool have = false;
            static float last_t[3] = { 0, 1, 0 }, filt[3] = { 0, 1, 0 }, vel[3] = { 0, 0, 0 };
            // The held axis: Raz's up as of the last jump (a door, a load),
            // kept while his up stays within [vr] horizon_lock_gravity_hold of it, so the
            // road's tilts show as the road tilting, not the view rocking.
            // Past that it is taken again (the spring turns there).
            static float anchor[3] = { 0, 1, 0 };
            const float jump = last_t[0] * t[0] + last_t[1] * t[1] + last_t[2] * t[2];
            memcpy(last_t, t, sizeof(t));
            // A view reset takes Raz's up again too, at once (any view: a tap
            // in first person leaves it for the reset).
            const bool cut = !have || seat.view_kind < 0 || dt <= 0.0f || jump < kGravJumpCos || in.reset || in.regrav;
            if ((in.reset || in.regrav) && have)
                log("god: view reset: the held up is Raz's again (%.2f %.2f %.2f)", t[0], t[1], t[2]);
            have = true;
            // The hold is for the lock levelled to his gravity only
            // (horizon_lock_gravity_levels): with the lock off (Sasha's
            // cube) the seats follow him as the game's camera does.
            const float hold_deg = in.lock && in.gravity ? config().horizon_lock_gravity_hold : 0.0f;
            const float hold_cos = cosf(hold_deg * 0.0174533f);
            float rv[3];        // this frame's turn: axis times angle, world
            if (cut)
            {
                memcpy(filt, t, sizeof(t));
                memcpy(anchor, t, sizeof(t));
                vel[0] = vel[1] = vel[2] = 0.0f;
                rotvec_between(u, t, seat.grav, rv);
            }
            else
            {
                const float kf = 1.0f - expf(-dt / kGravFilterSeconds);
                for (int i = 0; i < 3; ++i)
                    filt[i] += (t[i] - filt[i]) * kf;
                normalize3(filt);
                const float* goal = filt;
                if (hold_deg > 0.5f)
                {
                    const float ca = anchor[0] * filt[0] + anchor[1] * filt[1] + anchor[2] * filt[2];
                    if (ca < hold_cos)
                    {
                        memcpy(anchor, filt, sizeof(anchor));
                        log("god: held up taken again (Raz's up %.0f deg off it)", acosf(fmaxf(-1.0f, ca)) * 57.29578f);
                    }
                    goal = anchor;
                }
                float e[3];
                rotvec_between(u, goal, seat.grav, e);
                const float w = 1.0f / kGravSpringSeconds;
                // Spin about the up itself turns nothing that matters.
                const float vu = vel[0] * u[0] + vel[1] * u[1] + vel[2] * u[2];
                for (int i = 0; i < 3; ++i)
                {
                    vel[i] -= vu * u[i];
                    vel[i] += (w * w * e[i] - 2.0f * w * vel[i]) * dt;
                    rv[i] = vel[i] * dt;
                }
            }
            float axis[3] = { rv[0], rv[1], rv[2] };
            const float a = sqrtf(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
            if (a < 1e-6f || !normalize3(axis))
                return false;
            // Rodrigues: d = I cos a + sin a [axis]x + (1 - cos a) axis axis^T.
            const float ca = cosf(a), sa = sinf(a), v = 1.0f - ca;
            const float x = axis[0], y = axis[1], z = axis[2];
            const float r[3][3] = { { ca + x * x * v, x * y * v - z * sa, x * z * v + y * sa },
                                    { y * x * v + z * sa, ca + y * y * v, y * z * v - x * sa },
                                    { z * x * v - y * sa, z * y * v + x * sa, ca + z * z * v } };
            memcpy(d, r, sizeof(r));
            m3_mul(d, seat.grav, seat.grav);
            m3_orthonormalize(seat.grav);
            return true;
        }

        // The seat (out.pos / out.rot, the seats' frame) into the world.
        void seat_to_world(const GodSeatState& seat, GodFrameOut& out)
        {
            m3_vec(seat.grav, out.pos, out.pos);
            m3_mul(seat.grav, out.rot, out.rot);
        }
    }

    void god_frame(const GodFrameIn& world_in, GodSeatState& seat, GodFrameOut& out)
    {
        out.write_count = 0;
        out.seat = false;
        // The seats are worked out in the seats' frame (update_gravity):
        // `in` is the input in it; camera_writes and the glide take world.
        float g_old[3][3], d[3][3];
        memcpy(g_old, seat.grav, sizeof(g_old));
        const bool turned = update_gravity(world_in, seat, d);
        if (turned && seat.have)
        {
            // The centre turns about Raz with the frame.
            float a[3];
            m3_vec(g_old, seat.anchor, a);
            const float rel[3] = { a[0] - world_in.raz[0], a[1] - world_in.raz[1], a[2] - world_in.raz[2] };
            m3_vec(d, rel, a);
            for (int k = 0; k < 3; ++k)
                a[k] += world_in.raz[k];
            m3_tvec(seat.grav, a, seat.anchor);
        }
        GodFrameIn in = world_in;
        m3_tvec(seat.grav, world_in.raz, in.raz);
        m3_tvec(seat.grav, world_in.cam_pos, in.cam_pos);
        m3_tvec(seat.grav, world_in.raz_fwd, in.raz_fwd);
        m3_tmul(seat.grav, world_in.cam_rot, in.cam_rot);
        const bool level = in.view == kGodViewLevel;
        // A recentre (both stick clicks) is also the full reset of the
        // stick's session values, as in the Underworld mod.
        if (in.relatch && (seat.zoom != 1.0f || seat.size != 1.0f || seat.lift != 0.0f || seat.level_lift != 0.0f))
        {
            seat.zoom = seat.size = 1.0f;
            seat.lift = seat.level_lift = 0.0f;
            log("god: recentre: stick zoom, size and height reset");
        }
        // A view reset: the heights the stick clicked in added go back (not
        // the zoom or Raz's size); god mode's seat swings behind Raz, its
        // centre back on him.
        if (in.reset)
        {
            seat.lift = seat.level_lift = 0.0f;
            if (in.view == kGodViewGod && in.raz_fwd_ok)
            {
                const float fx = in.raz_fwd[0], fz = in.raz_fwd[2];
                const float h = sqrtf(fx * fx + fz * fz);
                if (h > 1e-3f)
                {
                    seat.away[0] = -fx / h;
                    seat.away[1] = 0.0f;
                    seat.away[2] = -fz / h;
                }
                if (seat.have)
                    for (int k = 0; k < 3; ++k)
                        seat.anchor[k] = in.raz[k];
            }
            log("god: view reset (view %d): behind Raz, height reset", in.view);
        }
        // One line when a click-and-push ends, with where it left things.
        static bool adjusting = false;
        if (adjusting && !in.stick_clicked)
        {
            if (level)
                log("god: classic view height %+.2f m", seat.level_lift);
            else if (in.view == kGodViewGod)
                log("god: Raz %.1f cm, seat height %.2f table m", fminf(fmaxf(config().god_raz_height_cm * seat.size, 1.0f), 125.0f),
                    config().god_height + seat.lift);
        }
        adjusting = in.view != kGodViewPlain && in.pad_ok && in.stick_clicked &&
                    (adjusting || shaped(in.stick_x) != 0.0f || shaped(in.stick_y) != 0.0f);
        if (in.view != kGodViewBody)
            seat.body_have = false;
        if (in.view == kGodViewBody)
        {
            body_seat(in, seat, out);
            out.seat = true;
            seat_to_world(seat, out);
            camera_writes(world_in, out, true, seat.grav);
            // The game camera this far behind the eyes (level heading): with
            // it inside Raz the game does not draw him at all (nor his
            // shadow; a cull on the camera's position, not traced yet).
            // Culling and movement only need its direction.
            float back[3];
            m3_vec(seat.grav, seat.body_heading, back);
            for (unsigned i = 0; i < out.write_count; ++i)
                if (out.writes[i].offset == 0x08)
                {
                    float p[3];
                    memcpy(p, out.writes[i].bytes, 12);
                    for (int k = 0; k < 3; ++k)
                        p[k] -= back[k] * kBodyCameraBack;
                    memcpy(out.writes[i].bytes, p, 12);
                }
        }
        else if (in.view == kGodViewPlain)
        {
            // The game camera itself (levelled in the seats' frame under
            // horizon lock; without it the frame cancels out).
            plain_view(in, seat, out);
            seat_to_world(seat, out);
            // First person under horizon lock: the levelled camera becomes a
            // seat and the game camera is aimed along the head, so the
            // culling follows the eyes, not the stick's hidden pitch.
            if (in.first_person && in.lock)
            {
                out.seat = true;
                camera_writes(world_in, out, true, seat.grav);
            }
        }
        else if (level)
        {
            level_seat(in, seat, out);
            out.seat = true;
            seat_to_world(seat, out);
            camera_writes(world_in, out, true, seat.grav);
        }
        else
        {
            // dt is in milliseconds (18 at 60 fps, measured).
            const float step = in.dt_ms > 0.0f && in.dt_ms < 100.0f ? in.dt_ms * 0.001f : 0.0f;
            const float turn = stick(in, step, seat);
            const GodOptions o = god_options(seat);
            const bool was = seat.have;
            god_seat_update(seat, in.raz, in.cam_rot, turn, in.relatch, o);
            out.scale = god_seat_factor(o);
            god_seat_pose(seat, o, out.pos, out.rot);
            if (!was)
                log("god: seat on (Raz at %.0f %.0f %.0f, seat %.0f %.0f %.0f, x%.1f)", in.raz[0], in.raz[1],
                    in.raz[2], out.pos[0], out.pos[1], out.pos[2], out.scale);
            out.seat = true;
            seat_to_world(seat, out);
            camera_writes(world_in, out, false, seat.grav);
        }
        // After the writes: the game culls for the view being glided to.
        glide(in, seat, out);
    }
}
