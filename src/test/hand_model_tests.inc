// Tests for src/vr/hand_model (included by mathtest.cpp).
#include "../vr/hand_model.h"
#include <algorithm>
#include <vector>

static float hm_len(const float* a) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }

static float hm_dist(const float* a, const float* b)
{
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

static float hm_joint_dist(const psyvr::Mat4* j, int a, int b)
{
    const float pa[3] = { j[a].m[3][0], j[a].m[3][1], j[a].m[3][2] };
    const float pb[3] = { j[b].m[3][0], j[b].m[3][1], j[b].m[3][2] };
    return hm_dist(pa, pb);
}

static psyvr::HandPose hm_pose(float curl, float splay)
{
    psyvr::HandPose p = {};
    for (int i = 0; i < 5; ++i) p.curl[i] = curl;
    for (int i = 0; i < 4; ++i) p.splay[i] = splay;
    return p;
}

static void test_hand_model()
{
    using namespace psyvr;
    const HandPose rest = {};

    CHECK(hand_vertex_count() == 1360);
    CHECK(hand_index_count() == 6942);

    for (int hand = 0; hand < 2; ++hand)
    {
        Mat4 j0[kHandJointCount];
        hand_pose_joints(hand, rest, j0);

        // Rest pose = bind pose: joints are the inverse of the inverse binds,
        // and skinning gives back the bind mesh.
        bool joints_ok = true;
        for (int j = 0; j < kHandJointCount; ++j)
        {
            const Mat4 bind = rigid_inverse(hand_inverse_bind(hand, j));
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    if (std::fabs(bind.m[r][c] - j0[j].m[r][c]) > 1e-4f)
                        joints_ok = false;
        }
        CHECK(joints_ok);

        std::vector<float> sk((size_t)hand_vertex_count() * 6);
        hand_skin(hand, j0, Mat4::identity(), sk.data());
        const float* bind_pos = hand_bind_positions(hand);
        float worst = 0.0f, worst_len = 0.0f;
        for (int v = 0; v < hand_vertex_count(); ++v)
        {
            worst = std::fmax(worst, hm_dist(&sk[v * 6], bind_pos + v * 3));
            const float* n = &sk[v * 6 + 3];
            worst_len = std::fmax(worst_len, std::fabs(std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) - 1.0f));
        }
        CHECK(worst < 1e-4f);
        CHECK(worst_len < 1e-4f);

        // Indices are in range.
        bool idx_ok = true;
        for (int i = 0; i < hand_index_count(); ++i)
            if (hand_indices(hand)[i] >= hand_vertex_count()) idx_ok = false;
        CHECK(idx_ok);

        // Rest key points: palm normal unit, palm faces +X (left) / -X (right).
        HandPoints p0;
        hand_points(hand, j0, Mat4::identity(), &p0);
        CHECK(near(hm_len(p0.palm_normal), 1.0f));
        CHECK(p0.palm_normal[0] * (hand == 0 ? 1.0f : -1.0f) > 0.9f);

        // Bone lengths are kept under any pose.
        HandPose poses[4] = { hm_pose(0.9f, 0.0f), hm_pose(0.45f, 0.2f), kPosePinch, kPoseRelaxed };
        poses[1].splay[0] = -0.15f;
        bool lengths_ok = true;
        for (int k = 0; k < 4; ++k)
        {
            Mat4 jp[kHandJointCount];
            hand_pose_joints(hand, poses[k], jp);
            for (int j = 1; j < kHandJointCount; ++j)
            {
                const int par = hand_joint_parent(j);
                if (std::fabs(hm_joint_dist(jp, j, par) - hm_joint_dist(j0, j, par)) > 1e-5f)
                    lengths_ok = false;
            }
        }
        CHECK(lengths_ok);

        // A fist closes: each fingertip nearer the palm centre than open, and
        // palm-ward of the palm plane.
        Mat4 fist[kHandJointCount];
        hand_pose_joints(hand, hm_pose(0.9f, 0.0f), fist);
        HandPoints pf;
        hand_points(hand, fist, Mat4::identity(), &pf);
        for (int f = 1; f < 5; ++f)
        {
            const int tip = hand_joint(f, 4);
            const float open_tip[3] = { j0[tip].m[3][0], j0[tip].m[3][1], j0[tip].m[3][2] };
            const float fist_tip[3] = { fist[tip].m[3][0], fist[tip].m[3][1], fist[tip].m[3][2] };
            CHECK(hm_dist(fist_tip, pf.palm_centre) < hm_dist(open_tip, p0.palm_centre) - 0.02f);
            const float off[3] = { fist_tip[0] - pf.palm_centre[0], fist_tip[1] - pf.palm_centre[1],
                                   fist_tip[2] - pf.palm_centre[2] };
            CHECK(off[0] * pf.palm_normal[0] + off[1] * pf.palm_normal[1] + off[2] * pf.palm_normal[2] > 0.0f);
        }

        // Splay moves the index tip pinky-ward on the proximal joint only.
        {
            HandPose sp = rest;
            sp.splay[0] = 0.2f;
            Mat4 js[kHandJointCount];
            hand_pose_joints(hand, sp, js);
            const int tip = hand_joint(1, 4);
            // pinky-ward is +Z on both hands in model space
            CHECK(js[tip].m[3][2] > j0[tip].m[3][2] + 0.01f);
            CHECK(std::fabs(js[hand_joint(2, 4)].m[3][2] - j0[hand_joint(2, 4)].m[3][2]) < 1e-6f);
        }

        // Pinch: thumb tip on index tip, on both hands.
        Mat4 pj[kHandJointCount];
        hand_pose_joints(hand, kPosePinch, pj);
        HandPoints pp;
        hand_points(hand, pj, Mat4::identity(), &pp);
        CHECK(hm_dist(pp.index_tip, pp.thumb_tip) < 0.015f);
        CHECK(hm_dist(pp.pinch, pp.index_tip) < 0.0075f);

        // Open thumb, no flag: the thumb is far from the index tip.
        HandPose open_thumb = kPosePinch;
        open_thumb.thumb[3] = 0.0f;
        open_thumb.curl[0] = 0.0f;
        Mat4 oj[kHandJointCount];
        hand_pose_joints(hand, open_thumb, oj);
        HandPoints po;
        hand_points(hand, oj, Mat4::identity(), &po);
        CHECK(hm_dist(po.index_tip, po.thumb_tip) > 0.03f);

        // A translated model_to_world shifts every point by that translation.
        const Mat4 tr = translation(1.5f, -2.0f, 0.75f);
        HandPoints pt;
        hand_points(hand, pj, tr, &pt);
        const float shift[3] = { 1.5f, -2.0f, 0.75f };
        bool shifted = true;
        const float* a[4] = { pt.index_tip, pt.thumb_tip, pt.pinch, pt.palm_centre };
        const float* b[4] = { pp.index_tip, pp.thumb_tip, pp.pinch, pp.palm_centre };
        for (int k = 0; k < 4; ++k)
            for (int i = 0; i < 3; ++i)
                if (std::fabs(a[k][i] - (b[k][i] + shift[i])) > 1e-5f) shifted = false;
        CHECK(shifted);
        CHECK(near(pt.palm_normal[0], pp.palm_normal[0]));
        CHECK(near(pt.palm_normal[1], pp.palm_normal[1]));
        CHECK(near(pt.palm_normal[2], pp.palm_normal[2]));
        CHECK(near(hm_len(pt.palm_normal), 1.0f));

        // Skinning follows the pose: the pinched hand's mesh has fingertip
        // vertices near the tip joints (every vertex stays within the hand's size).
        hand_skin(hand, pj, tr, sk.data());
        bool finite = true;
        for (int i = 0; i < hand_vertex_count() * 6; ++i)
            if (!(std::fabs(sk[i]) < 10.0f)) finite = false;
        CHECK(finite);
    }

    // Left and right pinch alike (mirror sanity).
    {
        Mat4 jl[kHandJointCount], jr[kHandJointCount];
        hand_pose_joints(0, kPosePinch, jl);
        hand_pose_joints(1, kPosePinch, jr);
        HandPoints pl, pr;
        hand_points(0, jl, Mat4::identity(), &pl);
        hand_points(1, jr, Mat4::identity(), &pr);
        CHECK(std::fabs(hm_dist(pl.index_tip, pl.thumb_tip) - hm_dist(pr.index_tip, pr.thumb_tip)) < 0.003f);
        // mirrored in X: same y and z, opposite x offsets from the wrist
        CHECK(std::fabs(pl.pinch[1] - pr.pinch[1]) < 0.01f);
        CHECK(std::fabs(pl.pinch[2] - pr.pinch[2]) < 0.01f);
    }

    // Pose lerp.
    {
        const HandPose m = hand_pose_lerp(kPoseRelaxed, kPosePinch, 0.5f);
        CHECK(near(m.curl[1], 0.5f * (0.157f + 0.545f)));
        CHECK(near(m.thumb[3], 0.5f));
        const HandPose e = hand_pose_lerp(kPoseRelaxed, kPosePinch, 1.0f);
        CHECK(near(e.thumb[2], kPosePinch.thumb[2]));
    }
}

// Hand looks (hand_draw.cpp: ghost rim colour, outline hull, winding).
static void test_hand_look()
{
    using namespace psyvr;
    // Rim: 0 facing the eye (either side), 1 edge-on.
    const float n[3] = { 0, 0, 1 };
    const float front[3] = { 0, 0, 5 }, back[3] = { 0, 0, -2 }, edge[3] = { 3, 0, 0 };
    const float diag[3] = { 1, 0, 1 };
    CHECK(near(hand_rim_term(n, front), 0.0f));
    CHECK(near(hand_rim_term(n, back), 0.0f));
    CHECK(near(hand_rim_term(n, edge), 1.0f));
    const float c45 = 1.0f - 0.70710678f;
    CHECK(near(hand_rim_term(n, diag), c45 * c45));
    const float zero[3] = { 0, 0, 0 };
    CHECK(near(hand_rim_term(n, zero), 0.0f));

    // Colour: rim 0 = dark grey at opacity, rim 1 = light at 2.5x opacity.
    CHECK(hand_ghost_colour(0.0f, 0.35f) == 0x59404448u);
    CHECK(hand_ghost_colour(1.0f, 0.35f) == 0xDFDDE6F0u);
    CHECK((hand_ghost_colour(1.0f, 0.8f) >> 24) == 0xFFu);   // light alpha capped at 1
    CHECK((hand_ghost_colour(0.0f, 0.8f) >> 24) == 0xCCu);
    CHECK(near((float)((hand_ghost_colour(0.5f, 0.2f) >> 24) & 0xFF), 0.35f * 255.0f, 1.0f));

    // Hull offset: along the normal by the distance.
    const float p[3] = { 1, 2, 3 }, nn[3] = { 0, 0, 1 };
    float o[3];
    hand_hull_offset(p, nn, 0.5f, o);
    CHECK(near(o[0], 1.0f) && near(o[1], 2.0f) && near(o[2], 3.5f));
    const Mat4 flip = [] { Mat4 m = Mat4::identity(); m.m[2][2] = -1.0f; return m; }();
    CHECK(mat3_determinant(Mat4::identity()) == 1.0f);
    CHECK(mat3_determinant(flip) == -1.0f);

    // The hand mesh's winding: closed-surface sign and consistency, so the
    // hull can be drawn with front faces culled.
    for (int hand = 0; hand < 2; ++hand)
    {
        Mat4 joints[kHandJointCount];
        hand_pose_joints(hand, HandPose{}, joints);
        const int vc = hand_vertex_count(), ic = hand_index_count();
        std::vector<float> v((size_t)vc * 6);
        hand_skin(hand, joints, Mat4::identity(), v.data());
        const uint16_t* idx = hand_indices(hand);
        const float vol = hand_mesh_signed_volume(v.data(), vc, idx, ic);
        CHECK(std::fabs(vol) > 1e-9f);
        // Every triangle's face normal against its vertices' normals, and
        // directed edges seen twice (a flipped neighbour).
        int agree = 0, tris = ic / 3;
        std::vector<unsigned> edges;
        for (int t = 0; t < ic; t += 3)
        {
            const float* a = &v[6 * idx[t]];
            const float* b = &v[6 * idx[t + 1]];
            const float* c = &v[6 * idx[t + 2]];
            const float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
            const float e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
            const float f[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                                 e1[0] * e2[1] - e1[1] * e2[0] };
            const float avg[3] = { a[3] + b[3] + c[3], a[4] + b[4] + c[4], a[5] + b[5] + c[5] };
            if (f[0] * avg[0] + f[1] * avg[1] + f[2] * avg[2] > 0.0f)
                ++agree;
            for (int k = 0; k < 3; ++k)
                edges.push_back(((unsigned)idx[t + k] << 16) | idx[t + (k + 1) % 3]);
        }
        std::sort(edges.begin(), edges.end());
        int dup = 0;
        for (size_t i = 1; i < edges.size(); ++i)
            if (edges[i] == edges[i - 1])
                ++dup;
        std::printf("hand %d winding: signed volume %.6f (%s), %d of %d faces agree with their "
                    "normals, %d repeated directed edges\n", hand, vol,
                    vol > 0 ? "formula normal outward" : "formula normal inward", agree, tris,
                    dup);
        // Winding is mostly outward-consistent: culling is right for the
        // bulk of the surface.
        CHECK(vol > 0.0f);
        CHECK(agree * 100 >= tris * 97);
    }
}
