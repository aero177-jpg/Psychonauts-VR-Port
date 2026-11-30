r"""Generate src/vr/hand_mesh_data.h from the WebXR generic-hand glbs.

Run:  python -I tools\gen_hand_mesh.py
Standard library only.  Reads third_party/webxr-hands/{left,right}.glb.

The glbs list their joints in an arbitrary order (pinky tip first) and hang
every joint directly off the Armature node with its world transform.  This
script re-orders joints into the OpenXR hand-joint order, builds the real
parent chain (wrist -> metacarpal -> proximal -> ... -> tip) and converts each
world transform to a transform relative to its parent.
"""
import json
import math
import os
import struct

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
SRC = os.path.join(ROOT, 'third_party', 'webxr-hands')
OUT = os.path.join(ROOT, 'src', 'vr', 'hand_mesh_data.h')

NAMES = ['wrist',
         'thumb-metacarpal', 'thumb-phalanx-proximal', 'thumb-phalanx-distal', 'thumb-tip']
for f in ('index', 'middle', 'ring', 'pinky'):
    NAMES += [f + '-finger-metacarpal', f + '-finger-phalanx-proximal',
              f + '-finger-phalanx-intermediate', f + '-finger-phalanx-distal',
              f + '-finger-tip']
PARENT = [-1, 0, 1, 2, 3]
for f in range(4):
    b = 5 + 5 * f
    PARENT += [0, b, b + 1, b + 2, b + 3]


def load_glb(path):
    d = open(path, 'rb').read()
    jl = struct.unpack_from('<I', d, 12)[0]
    j = json.loads(d[20:20 + jl])
    off = 20 + jl
    bl = struct.unpack_from('<I', d, off)[0]
    blob = d[off + 8:off + 8 + bl]
    return j, blob


def accessor(j, blob, idx):
    a = j['accessors'][idx]
    bv = j['bufferViews'][a['bufferView']]
    n = a['count']
    nc = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}[a['type']]
    fmt = {5126: 'f', 5121: 'B', 5123: 'H'}[a['componentType']]
    off = bv.get('byteOffset', 0) + a.get('byteOffset', 0)
    vals = struct.unpack_from('<%d%s' % (n * nc, fmt), blob, off)
    return [vals[i * nc:(i + 1) * nc] for i in range(n)]


# 4x4 column-vector matrices as lists of rows.
def mat_mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def quat_to_rot(q):
    x, y, z, w = q
    return [[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
            [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
            [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]


def rot_to_quat(r):
    t = r[0][0] + r[1][1] + r[2][2]
    if t > 0:
        s = math.sqrt(t + 1) * 2
        q = [(r[2][1] - r[1][2]) / s, (r[0][2] - r[2][0]) / s, (r[1][0] - r[0][1]) / s, s / 4]
    elif r[0][0] > r[1][1] and r[0][0] > r[2][2]:
        s = math.sqrt(1 + r[0][0] - r[1][1] - r[2][2]) * 2
        q = [s / 4, (r[0][1] + r[1][0]) / s, (r[0][2] + r[2][0]) / s, (r[2][1] - r[1][2]) / s]
    elif r[1][1] > r[2][2]:
        s = math.sqrt(1 + r[1][1] - r[0][0] - r[2][2]) * 2
        q = [(r[0][1] + r[1][0]) / s, s / 4, (r[1][2] + r[2][1]) / s, (r[0][2] - r[2][0]) / s]
    else:
        s = math.sqrt(1 + r[2][2] - r[0][0] - r[1][1]) * 2
        q = [(r[0][2] + r[2][0]) / s, (r[1][2] + r[2][1]) / s, s / 4, (r[1][0] - r[0][1]) / s]
    n = math.sqrt(sum(c * c for c in q))
    q = [c / n for c in q]
    if q[3] < 0:
        q = [-c for c in q]
    return q


def node_world(n):
    r = quat_to_rot(n.get('rotation', [0, 0, 0, 1]))   # scale is 1 +- 1e-6, ignored
    t = n.get('translation', [0, 0, 0])
    return [r[0] + [t[0]], r[1] + [t[1]], r[2] + [t[2]], [0, 0, 0, 1]]


def rigid_inv(m):
    r = [[m[j][i] for j in range(3)] for i in range(3)]
    t = [-sum(r[i][k] * m[k][3] for k in range(3)) for i in range(3)]
    return [r[0] + [t[0]], r[1] + [t[1]], r[2] + [t[2]], [0, 0, 0, 1]]


def convert(name):
    j, blob = load_glb(os.path.join(SRC, name + '.glb'))
    skin = j['skins'][0]
    prim = j['meshes'][0]['primitives'][0]
    pos = accessor(j, blob, prim['attributes']['POSITION'])
    nor = accessor(j, blob, prim['attributes']['NORMAL'])
    jnt = accessor(j, blob, prim['attributes']['JOINTS_0'])
    wgt = accessor(j, blob, prim['attributes']['WEIGHTS_0'])
    idx = [v[0] for v in accessor(j, blob, prim['indices'])]
    ibm_file = accessor(j, blob, skin['inverseBindMatrices'])
    # skin joint slot -> OpenXR joint
    remap = []
    world = [None] * 25
    ibm = [None] * 25
    for slot, node in enumerate(skin['joints']):
        k = NAMES.index(j['nodes'][node]['name'])
        remap.append(k)
        world[k] = node_world(j['nodes'][node])
        ibm[k] = ibm_file[slot]       # column-major glTF == row-major row-vector
    # the Armature (and mesh node) must be identity, or the maths below is wrong
    for n in j['nodes']:
        if n['name'] == 'Armature' or n.get('mesh') is not None:
            assert not any(k in n for k in ('translation', 'rotation', 'scale', 'matrix')), n['name']
    # consistency: file inverse bind == inverse of the node world transforms
    err = 0
    for k in range(25):
        inv = rigid_inv(world[k])
        for c in range(4):
            for r in range(4):
                err = max(err, abs(ibm[k][c * 4 + r] - inv[r][c]))
    print('%s: max |IBM - inv(node world)| = %.2g' % (name, err))
    loc = []
    for k in range(25):
        w = world[k]
        if PARENT[k] >= 0:
            w = mat_mul(rigid_inv(world[PARENT[k]]), w)
        loc.append((rot_to_quat([row[:3] for row in w[:3]]), [w[0][3], w[1][3], w[2][3]]))
    jj = [[remap[s] for s in v] for v in jnt]
    ww = []
    for v in wgt:
        s = sum(v)
        ww.append([c / s for c in v])

    def p(k):
        return [world[k][i][3] for i in range(3)]
    return dict(pos=pos, nor=nor, jnt=jj, wgt=ww, idx=idx, ibm=ibm, loc=loc, p=p,
                bmin=[min(v[i] for v in pos) for i in range(3)],
                bmax=[max(v[i] for v in pos) for i in range(3)])


def fl(vals):
    return ','.join(('%.6g' % v) if abs(v) > 1e-9 else '0' for v in vals)


def emit_array(out, ctype, name, rows, fmt):
    out.append('static const %s %s[] = {\n' % (ctype, name))
    line = ''
    for r in rows:
        s = fmt(r) + ','
        if len(line) + len(s) > 110:
            out.append(line + '\n')
            line = ''
        line += s
    out.append(line + '\n};\n')


HEADER = """#pragma once
// GENERATED by tools/gen_hand_mesh.py from third_party/webxr-hands/left.glb and
// right.glb.  Do not edit by hand; rerun:  python -I tools\\gen_hand_mesh.py
//
// Hand model: WebXR Input Profiles "generic-hand" (immersive-web/webxr-input-
// profiles), (c) W3C, distributed under the W3C Software and Document License
// (third_party/webxr-hands/LICENSE.md, THIRD_PARTY_NOTICES.md).
//
// Coordinate convention (both hands): the glb's own space, right-handed
// glTF metres, hand-local, as stored (no axis change).  Measured from the data:
//   fingers point along -Y (wrist at y = +0.056, middle tip at y = -0.121);
//   +Z runs from the thumb side to the pinky side (thumb tip z = -0.07, pinky
//   z = +0.06) on BOTH hands; the palm faces +X on the left hand and -X on the
//   right hand (the hands are mirrored in X); the back of the hand is the
//   other way.  The origin is NOT the wrist: the wrist joint sits at
//   (-0.037, 0.056, 0.008) on the left hand, mirrored in X on the right.
//   Raw measurements:
%s
//
// Joints use the OpenXR / WebXR hand order: 0 wrist; 1..4 thumb metacarpal,
// proximal, distal, tip; then index, middle, ring, pinky at 5,10,15,20, each
// metacarpal, proximal, intermediate, distal, tip.  (The glb stores them in a
// different order, hung flat off the Armature; the generator re-orders them and
// builds the parent chain.)  Matrices are row-vector, row-major (v' = v * M,
// translation in row 3), the same as truvr::Mat4.  Rest locals are relative
// to the parent joint, 7 floats each: quaternion xyzw (glTF column-vector
// rotation) then translation.  Inverse bind matrices are the glb's, as stored.
#include <cstdint>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4305)   // double literal to float: values are exact enough
#endif

namespace truvr
{
namespace hand_mesh_data
{
"""


def main():
    hands = [convert('left'), convert('right')]
    nv = len(hands[0]['pos'])
    ni = len(hands[0]['idx'])
    for h in hands:
        assert len(h['pos']) == nv and len(h['idx']) == ni

    def sub(a, b):
        return [a[i] - b[i] for i in range(3)]
    notes = []
    for nm, h in zip(('left', 'right'), hands):
        p = h['p']
        fwd = sub(p(11), p(0))          # wrist -> middle proximal
        pinky = sub(p(21), p(6))        # index proximal -> pinky proximal
        thumb = sub(p(4), p(0))         # wrist -> thumb tip
        w = p(0)
        notes.append('//   %s: wrist (%.4f %.4f %.4f); wrist->middle proximal (%.3f %.3f %.3f);\n'
                     '//     index->pinky proximal (%.3f %.3f %.3f); wrist->thumb tip (%.3f %.3f %.3f);\n'
                     '//     bounds x %.3f..%.3f y %.3f..%.3f z %.3f..%.3f'
                     % ((nm, w[0], w[1], w[2]) + tuple(fwd) + tuple(pinky) + tuple(thumb) +
                        (h['bmin'][0], h['bmax'][0], h['bmin'][1], h['bmax'][1],
                         h['bmin'][2], h['bmax'][2])))
    out = [HEADER % '\n'.join(notes)]
    out.append('static const int kVertexCount = %d;\nstatic const int kIndexCount = %d;\n' % (nv, ni))
    out.append('static const signed char kParent[25] = {%s};\n' % ','.join(str(x) for x in PARENT))
    for hi, nm in enumerate(('Left', 'Right')):
        h = hands[hi]
        out.append('\n// ---- %s hand ----\n' % nm.lower())
        emit_array(out, 'float', 'k%sPositions' % nm, h['pos'], lambda r: fl(r))
        emit_array(out, 'float', 'k%sNormals' % nm, h['nor'], lambda r: fl(r))
        emit_array(out, 'uint8_t', 'k%sJoints' % nm, h['jnt'], lambda r: ','.join(str(c) for c in r))
        emit_array(out, 'float', 'k%sWeights' % nm, h['wgt'], lambda r: fl(r))
        emit_array(out, 'uint16_t', 'k%sIndices' % nm, [[i] for i in h['idx']], lambda r: str(r[0]))
        emit_array(out, 'float', 'k%sRestLocal' % nm, h['loc'], lambda r: fl(list(r[0]) + list(r[1])))
        emit_array(out, 'float', 'k%sInverseBind' % nm, h['ibm'], lambda r: fl(r))
    out.append('\n} // namespace hand_mesh_data\n} // namespace truvr\n\n'
               '#ifdef _MSC_VER\n#pragma warning(pop)\n#endif\n')
    with open(OUT, 'w', newline='\n') as f:
        f.write(''.join(out))
    print('wrote', OUT, os.path.getsize(OUT), 'bytes')


main()
