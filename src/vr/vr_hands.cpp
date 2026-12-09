#include "vr_hands.h"
#include "finger_input.h"
#include "hand_model.h"
#include "stereo.h"
#include "vr_math.h"
#include "vr_session.h"
#include "xr_runtime.h"

#include "../common/config.h"
#include "../common/log.h"
#include "../proxy/game_psy.h"

#include <windows.h>

#include <cmath>
#include <cstring>
#include <vector>

namespace psyvr
{
    namespace
    {
        // The palm sits this far off the grip's axis, toward the palm side
        // (the handle is in front of the palm). The Underworld mod's value.
        const float kPalmInset = 0.035f;
        // The least curl of the index to pinky (finger_input.h; 0.9 = a fist).
        const float kRestCurl = 0.25f;

        bool g_have_model_to_grip = false;
        Mat4 g_model_to_grip[2];
        FingerCurls g_curls[2];
        LARGE_INTEGER g_last{};
        bool g_was_shown = false;
        unsigned g_frames = 0;

        struct ColourVertex { float x, y, z; DWORD colour; };
        std::vector<float> g_skin;              // 6 floats a vertex
        std::vector<ColourVertex> g_vertices;

        // Our own depth surface, when the one bound at Present does not fit
        // the back buffer (then the world does not hide the hands).
        IDirect3DSurface9* g_own_depth = nullptr;
        D3DSURFACE_DESC g_own_depth_for{};
        bool g_own_depth_failed = false;

        // The model placed on an OpenXR grip pose (metres, OpenXR axes,
        // row-vector): the model's palm faces the grip's +x on the left hand
        // and -x on the right (the spec's palm normals), fingers along -z,
        // thumb up; the rest palm centre kPalmInset off the grip's axis
        // toward the palm side. (Underworld's god_hand_model_to_grip.)
        Mat4 model_to_grip(int hand)
        {
            Mat4 r = Mat4::identity();
            r.m[1][1] = 0.0f; r.m[1][2] = 1.0f;
            r.m[2][1] = -1.0f; r.m[2][2] = 0.0f;
            Mat4 rest[kHandJointCount];
            HandPose open{};
            hand_pose_joints(hand, open, rest);
            HandPoints p{};
            hand_points(hand, rest, r, &p);
            const float side = hand == 0 ? -1.0f : 1.0f;   // away from the palm normal
            const float want[3] = { side * kPalmInset, 0.0f, 0.0f };
            for (int k = 0; k < 3; ++k)
                r.m[3][k] = want[k] - p.palm_centre[k];
            return r;
        }

        float frame_seconds()
        {
            LARGE_INTEGER now{}, freq{};
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&freq);
            const float dt = g_last.QuadPart && freq.QuadPart
                ? (float)((double)(now.QuadPart - g_last.QuadPart) / (double)freq.QuadPart) : 0.0f;
            g_last = now;
            return dt;
        }

        FingerInput read_input(int hand)
        {
            FingerInput in{};
            const XrControllerKind kind = xr_input_controller(hand);
            in.has_sensors = kind == XrControllerTouch || kind == XrControllerIndex;
            if (kind == XrControllerNone || !xr_input_active())
                return in;
            in.trigger = xr_input_trigger(hand);
            in.grip = xr_input_squeeze(hand);
            in.touch_trigger = xr_input_button(hand, XrTouchTrigger);
            in.touch_thumb = xr_input_button(hand, XrTouchThumb);
            in.thumb_button = xr_input_button(hand, XrButtonPrimary) ||
                              xr_input_button(hand, XrButtonSecondary) ||
                              xr_input_button(hand, XrButtonStick);
            return in;
        }

        // Grip (game axes, game units) -> eye, for the model: the model on
        // the OpenXR grip, z mirrored into the game's left-handed axes and
        // scaled to game units, then the grip's pose in the eye.
        Mat4 model_to_eye(int hand, const Mat4& hand_to_eye, float units_per_metre)
        {
            Mat4 s = Mat4::identity();
            s.m[0][0] = units_per_metre;
            s.m[1][1] = units_per_metre;
            s.m[2][2] = -units_per_metre;
            return g_model_to_grip[hand] * s * hand_to_eye;
        }

        bool depth_fits(IDirect3DSurface9* depth, const D3DSURFACE_DESC& t)
        {
            D3DSURFACE_DESC d{};
            return depth && SUCCEEDED(depth->GetDesc(&d)) && d.Width >= t.Width && d.Height >= t.Height &&
                   d.MultiSampleType == t.MultiSampleType && d.MultiSampleQuality == t.MultiSampleQuality;
        }

        IDirect3DSurface9* own_depth_for(IDirect3DDevice9* device, const D3DSURFACE_DESC& t)
        {
            if (g_own_depth_failed)
                return nullptr;
            if (g_own_depth && (g_own_depth_for.Width != t.Width || g_own_depth_for.Height != t.Height ||
                                g_own_depth_for.MultiSampleType != t.MultiSampleType ||
                                g_own_depth_for.MultiSampleQuality != t.MultiSampleQuality))
            {
                g_own_depth->Release();
                g_own_depth = nullptr;
            }
            if (!g_own_depth)
            {
                const HRESULT hr = device->CreateDepthStencilSurface(t.Width, t.Height, D3DFMT_D24S8,
                    t.MultiSampleType, t.MultiSampleQuality, TRUE, &g_own_depth, nullptr);
                if (FAILED(hr) || !g_own_depth)
                {
                    g_own_depth = nullptr;
                    g_own_depth_failed = true;     // until the next device reset
                    log("hands: no depth surface of our own (0x%08lX, %ux%u ms %d)", hr, t.Width, t.Height,
                        (int)t.MultiSampleType);
                    return nullptr;
                }
                g_own_depth_for = t;
            }
            return g_own_depth;
        }

        void set_states(IDirect3DDevice9* d)
        {
            d->SetVertexShader(nullptr);
            d->SetPixelShader(nullptr);
            d->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
            for (DWORD s = 0; s < 8; ++s)
                d->SetTexture(s, nullptr);
            d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
            d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
            d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
            d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
            d->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
            d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
            d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
            d->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
            d->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
            d->SetRenderState(D3DRS_LIGHTING, FALSE);
            d->SetRenderState(D3DRS_FOGENABLE, FALSE);
            d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
            d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
            d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
            d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
            d->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
            d->SetRenderState(D3DRS_COLORWRITEENABLE, 0x7);
            d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
            d->SetRenderState(D3DRS_DEPTHBIAS, 0);
            d->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
            D3DMATRIX identity;
            memcpy(&identity, Mat4::identity().m, sizeof(identity));
            d->SetTransform(D3DTS_WORLD, &identity);
            d->SetTransform(D3DTS_VIEW, &identity);
        }

        // One hand's skinned mesh (eye space, 6 floats a vertex) as ghost
        // vertices: rim-lit colour, seen from the eye at the origin.
        void ghost_vertices(const float* v, int n, float opacity)
        {
            g_vertices.resize((size_t)n);
            const float origin[3] = { 0.0f, 0.0f, 0.0f };
            for (int i = 0; i < n; ++i)
            {
                const float* p = v + 6 * i;
                ColourVertex& o = g_vertices[(size_t)i];
                o.x = p[0]; o.y = p[1]; o.z = p[2];
                const float to_eye[3] = { origin[0] - p[0], origin[1] - p[1], origin[2] - p[2] };
                o.colour = hand_ghost_colour(hand_rim_term(p + 3, to_eye), opacity);
            }
        }

        // The finger pose this frame for a hand, from its controller.
        HandPose hand_pose(int hand, float dt)
        {
            // A slight curl at rest (index to pinky), so an open hand looks
            // relaxed rather than flat.
            finger_curls_step(g_curls[hand], read_input(hand), kRestCurl, dt);
            HandPose pose = kPoseRelaxed;
            for (int f = 0; f < 5; ++f)
                pose.curl[f] = g_curls[hand].curl[f];
            // finger_input's spread is an amount (0.4 open .. 0.55); the
            // relaxed pose's splay angles scaled by it.
            for (int f = 0; f < 4; ++f)
                pose.splay[f] = kPoseRelaxed.splay[f] * g_curls[hand].spread[f] * 2.0f;
            pose.thumb[3] = 0.0f;
            return pose;
        }
    }

    int vr_hand_grip_points(int hand, float (*out)[3])
    {
        if (hand < 0 || hand > 1 || !out)
            return 0;
        static bool have[2] = {};
        static float pts[2][kHandGripPoints][3];
        if (!have[hand])
        {
            Mat4 j[kHandJointCount];
            hand_pose_joints(hand, kPoseRelaxed, j);
            const Mat4 to_grip = model_to_grip(hand);
            HandPoints hp{};
            hand_points(hand, j, to_grip, &hp);
            static const int kJoint[8] = { kJointWrist, kJointThumbTip, kJointIndexTip, hand_joint(2, 4),
                                           hand_joint(3, 4), hand_joint(4, 4), kJointIndexProximal,
                                           hand_joint(4, 1) };
            for (int i = 0; i < 8; ++i)
            {
                const float* p = j[kJoint[i]].m[3];
                for (int k = 0; k < 3; ++k)
                    pts[hand][i][k] = p[0] * to_grip.m[0][k] + p[1] * to_grip.m[1][k] + p[2] * to_grip.m[2][k] +
                                      to_grip.m[3][k];
            }
            for (int k = 0; k < 3; ++k)
                pts[hand][8][k] = hp.palm_centre[k];
            have[hand] = true;
        }
        memcpy(out, pts[hand], sizeof(pts[hand]));
        return kHandGripPoints;
    }

    void vr_hand_grip_palm(int hand, float centre[3], float normal[3])
    {
        if (hand < 0 || hand > 1)
            return;
        static bool have[2] = {};
        static HandPoints hp[2];
        if (!have[hand])
        {
            Mat4 j[kHandJointCount];
            HandPose open{};
            hand_pose_joints(hand, open, j);
            hand_points(hand, j, model_to_grip(hand), &hp[hand]);
            have[hand] = true;
        }
        memcpy(centre, hp[hand].palm_centre, 12);
        memcpy(normal, hp[hand].palm_normal, 12);
    }

    void vr_hands_release()
    {
        if (g_own_depth)
            g_own_depth->Release();
        g_own_depth = nullptr;
        g_own_depth_failed = false;
    }

    void vr_hands_draw(IDirect3DDevice9* device, IDirect3DSurface9* back)
    {
        const float dt = frame_seconds();
        const bool want = device && back && stereo_active() && stereo_last_frame_had_scene() &&
                          game_ghost_hands_wanted();
        if (want != g_was_shown)
        {
            g_was_shown = want;
            log("hands: ghost hands %s", want ? "shown" : "hidden");
            if (!want)
                for (FingerCurls& c : g_curls)
                    finger_curls_reset(c);
        }
        if (!want)
            return;
        float depth_terms[3];
        if (!stereo_main_projection(depth_terms) || !(depth_terms[0] > 0.0f))
            return;
        D3DSURFACE_DESC bd{};
        if (FAILED(back->GetDesc(&bd)) || bd.Width < 2 || !bd.Height)
            return;
        if (!g_have_model_to_grip)
        {
            for (int h = 0; h < 2; ++h)
                g_model_to_grip[h] = model_to_grip(h);
            g_have_model_to_grip = true;
        }

        // The finger poses once a frame; the skinning per eye (eye space).
        Mat4 joints[2][kHandJointCount];
        bool have[2] = { false, false };
        Mat4 probe;
        for (int h = 0; h < 2; ++h)
            if (vr_hand_to_eye(h, 0, &probe, nullptr))
            {
                hand_pose_joints(h, hand_pose(h, dt), joints[h]);
                have[h] = true;
            }
        if (!have[0] && !have[1])
            return;

        IDirect3DStateBlock9* saved = nullptr;
        if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &saved)) || !saved)
            return;
        IDirect3DSurface9* saved_rt = nullptr;
        IDirect3DSurface9* saved_ds = nullptr;
        device->GetRenderTarget(0, &saved_rt);
        device->GetDepthStencilSurface(&saved_ds);
        device->SetRenderTarget(0, back);
        IDirect3DSurface9* depth = saved_ds;
        const bool own = !depth_fits(saved_ds, bd);
        if (own)
        {
            depth = own_depth_for(device, bd);
            static unsigned told = 0;
            if (told < 5)
            {
                ++told;
                D3DSURFACE_DESC d{};
                if (saved_ds)
                    saved_ds->GetDesc(&d);
                log("hands: the bound depth (%s%ux%u ms %d) does not fit the back buffer (%ux%u ms %d); %s",
                    saved_ds ? "" : "none, ", d.Width, d.Height, (int)d.MultiSampleType, bd.Width, bd.Height,
                    (int)bd.MultiSampleType, depth ? "drawn over everything" : "not drawn");
            }
            if (depth)
            {
                device->SetDepthStencilSurface(depth);
                const D3DVIEWPORT9 full{ 0, 0, bd.Width, bd.Height, 0.0f, 1.0f };
                device->SetViewport(&full);
                device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
            }
        }
        if (depth)
        {
            set_states(device);
            const float opacity = config().ghost_hands_opacity;
            const int n = hand_vertex_count();
            g_skin.resize((size_t)n * 6);
            unsigned drawn = 0;
            for (int eye = 0; eye < 2; ++eye)
            {
                const DWORD half = bd.Width / 2;
                const D3DVIEWPORT9 vp{ (DWORD)eye * half, 0, half, bd.Height, 0.0f, 1.0f };
                device->SetViewport(&vp);
                // The eye's field of view with the game's depth terms, as
                // stereo.cpp draws the scene, so the depth test matches.
                Mat4 proj = vr_eye_projection(eye, depth_terms[0], depth_terms[0] * 1000.0f);
                proj.m[2][2] = depth_terms[1];
                proj.m[3][2] = depth_terms[2];
                D3DMATRIX p;
                memcpy(&p, proj.m, sizeof(p));
                device->SetTransform(D3DTS_PROJECTION, &p);
                for (int h = 0; h < 2; ++h)
                {
                    Mat4 hand_to_eye;
                    float units = 0.0f;
                    if (!have[h] || !vr_hand_to_eye(h, eye, &hand_to_eye, &units) || !(units > 0.0f))
                        continue;
                    hand_skin(h, joints[h], model_to_eye(h, hand_to_eye, units), g_skin.data());
                    // Back faces off: which winding faces the eye depends on
                    // the mirror in the placement (eye space: det 1).
                    const float volume = hand_mesh_signed_volume(g_skin.data(), n, hand_indices(h),
                                                                 hand_index_count());
                    device->SetRenderState(D3DRS_CULLMODE, volume >= 0.0f ? D3DCULL_CCW : D3DCULL_CW);
                    ghost_vertices(g_skin.data(), n, opacity);
                    device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, (UINT)n,
                                                   (UINT)(hand_index_count() / 3), hand_indices(h),
                                                   D3DFMT_INDEX16, g_vertices.data(), sizeof(ColourVertex));
                    ++drawn;
                }
            }
            if (g_frames++ % 3000 == 0)
                log("hands: ghost hands drawn (%u hand-eyes this frame, depth %s, near %.3f)", drawn,
                    own ? "our own" : "the scene's", depth_terms[0]);
        }
        // The targets first: setting one resets the viewport, which the
        // state block then puts back.
        device->SetRenderTarget(0, saved_rt);
        device->SetDepthStencilSurface(saved_ds);
        saved->Apply();
        saved->Release();
        if (saved_rt)
            saved_rt->Release();
        if (saved_ds)
            saved_ds->Release();
    }
}
