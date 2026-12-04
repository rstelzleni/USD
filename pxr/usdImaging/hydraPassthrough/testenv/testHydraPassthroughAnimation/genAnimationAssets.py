#!/usr/bin/env python
#
# Generates the committed test assets for the HydraPassthrough animation
# tests. Run inside the builder container:
#
#   python /src/USD/pxr/usdImaging/hydraPassthrough/testenv/\
#       testHydraPassthroughAnimation/genAnimationAssets.py [outDir]
#
# outDir defaults to the "assets" directory next to this script. The output
# is committed so reviews can diff it; re-running must reproduce it exactly.
#
# Every asset describes itself in customLayerData["animTest"]:
#
#   description      what the case exercises
#   requests         list of [start, end, stride] ranges the harness renders
#   expectTracks     list of "primPath.property" that must have a track
#                    over the full authored range
#   expectNoTracks   list of "primPath.property" that must NOT have a track
#   renderSettings   optional dict passed to RenderSettings (refineLevel)
#   knownLimitation  optional string; the harness records, not fails, the
#                    checks named in "limitationChecks"
#   limitationChecks optional list of check names (see HARNESS.md)
#
# Property names are the track property namespace from the plan
# (transform, visibility, points, normals, instanceTransforms,
# primvars:<name>, focalLength, intensity, color, params:<input>).
# The harness spec (HARNESS.md) defines how each is checked.

import math
import os
import shutil
import sys

from pxr import Gf, Sdf, Ts, Usd, UsdGeom, UsdLux, UsdShade, UsdSkel, Vt

HERE = os.path.dirname(os.path.abspath(__file__))


# ---------------------------------------------------------------------------
# helpers

def new_stage(out_dir, name, start=1, end=24, tcps=24, set_range=True):
    path = os.path.join(out_dir, name + '.usda')
    layer = Sdf.Layer.CreateNew(path)
    stage = Usd.Stage.Open(layer)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    if set_range:
        stage.SetStartTimeCode(start)
        stage.SetEndTimeCode(end)
    stage.SetTimeCodesPerSecond(tcps)
    return stage


def describe(stage, description, requests, expect_tracks=(),
             expect_no_tracks=(), render_settings=None,
             known_limitation=None, limitation_checks=()):
    info = {
        'description': description,
        'requests': Vt.Vec3dArray([Gf.Vec3d(*r) for r in requests]),
        'expectTracks': Vt.StringArray(list(expect_tracks)),
        'expectNoTracks': Vt.StringArray(list(expect_no_tracks)),
    }
    if render_settings:
        info['renderSettings'] = render_settings
    if known_limitation:
        info['knownLimitation'] = known_limitation
        info['limitationChecks'] = Vt.StringArray(list(limitation_checks))
    layer = stage.GetRootLayer()
    data = dict(layer.customLayerData)
    data['animTest'] = info
    layer.customLayerData = data


def save(stage):
    stage.GetRootLayer().Save()


def cube(stage, path, size=1.0, subdiv='none'):
    """An 8-point cube with a faceVarying st primvar (exercises welding)."""
    h = size * 0.5
    mesh = UsdGeom.Mesh.Define(stage, path)
    mesh.CreateSubdivisionSchemeAttr(subdiv)
    mesh.CreatePointsAttr(Vt.Vec3fArray([
        (-h, -h, h), (h, -h, h), (-h, h, h), (h, h, h),
        (-h, h, -h), (h, h, -h), (-h, -h, -h), (h, -h, -h)]))
    mesh.CreateFaceVertexCountsAttr(Vt.IntArray([4] * 6))
    mesh.CreateFaceVertexIndicesAttr(Vt.IntArray([
        0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6,
        6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]))
    st = UsdGeom.PrimvarsAPI(mesh).CreatePrimvar(
        'st', Sdf.ValueTypeNames.TexCoord2fArray,
        UsdGeom.Tokens.faceVarying)
    st.Set(Vt.Vec2fArray([(0, 0), (1, 0), (1, 1), (0, 1)] * 6))
    return mesh


def quad(stage, path):
    mesh = UsdGeom.Mesh.Define(stage, path)
    mesh.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.none)
    mesh.CreatePointsAttr(
        Vt.Vec3fArray([(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]))
    mesh.CreateFaceVertexCountsAttr(Vt.IntArray([4]))
    mesh.CreateFaceVertexIndicesAttr(Vt.IntArray([0, 1, 2, 3]))
    return mesh


def frames(start, end):
    return range(int(start), int(end) + 1)


def mesh_tracks(path, *props):
    return ['%s.%s' % (path, p) for p in props]


# ---------------------------------------------------------------------------
# cases

def case_static(out):
    s = new_stage(out, 'static')
    cube(s, '/World/Cube')
    UsdLux.DistantLight.Define(s, '/World/Sun')
    cam = UsdGeom.Camera.Define(s, '/World/Cam')
    cam.AddTranslateOp().Set(Gf.Vec3d(0, 0, 10))
    describe(s,
        'No animation. Animation requests produce zero tracks, and the base '
        'render is identical to the pre-change baseline.',
        requests=[(1, 24, 1)],
        expect_no_tracks=mesh_tracks('/World/Cube', 'transform', 'points')
            + ['/World/Cam.transform'])
    save(s)


def case_canonical_default_and_samples(out):
    s = new_stage(out, 'canonical_default_and_samples', 1, 10)
    c = cube(s, '/World/Cube')
    op = c.AddTranslateOp()
    op.Set(Gf.Vec3d(100, 0, 0))  # default, must NOT be the base value
    for f in frames(1, 10):
        op.Set(Gf.Vec3d(f, 0, 0), f)
    describe(s,
        'Attribute has both a default and time samples. The base render uses '
        'startTimeCode (1), so samples win over the default.',
        requests=[(1, 10, 1)],
        expect_tracks=mesh_tracks('/World/Cube', 'transform'))
    save(s)


def case_canonical_late_start(out):
    s = new_stage(out, 'canonical_late_start', 10, 20)
    c = cube(s, '/World/Cube')
    op = c.AddTranslateOp()
    for f in frames(1, 20):
        op.Set(Gf.Vec3d(f, 0, 0), f)
    describe(s,
        'Samples start at 1 but startTimeCode is 10. The base render is '
        'evaluated at 10, not at the first sample.',
        requests=[(10, 20, 1), (1, 9, 1)],
        expect_tracks=mesh_tracks('/World/Cube', 'transform'))
    save(s)


def case_canonical_no_start(out):
    s = new_stage(out, 'canonical_no_start', set_range=False)
    c = cube(s, '/World/Cube')
    op = c.AddTranslateOp()
    for f in frames(5, 15):
        op.Set(Gf.Vec3d(f, 0, 0), f)
    describe(s,
        'No startTimeCode/endTimeCode authored. The base render is evaluated '
        'at EarliestTime (value held from the first sample, frame 5).',
        requests=[(5, 15, 1)],
        expect_tracks=mesh_tracks('/World/Cube', 'transform'))
    save(s)


def case_xform_hierarchy(out):
    s = new_stage(out, 'xform_hierarchy')
    parent = UsdGeom.Xform.Define(s, '/World/Parent')
    rot = parent.AddRotateYOp()
    for f in frames(1, 24):
        rot.Set(15.0 * (f - 1), f)
    child = cube(s, '/World/Parent/Child')
    child.AddTranslateOp().Set(Gf.Vec3d(2, 0, 0))
    gc = UsdGeom.Xform.Define(s, '/World/Parent/Child/Inner')
    gc.AddTranslateOp().Set(Gf.Vec3d(0, 1, 0))
    cube(s, '/World/Parent/Child/Inner/Grandchild', 0.25)
    sib = cube(s, '/World/StaticSibling')
    sib.AddTranslateOp().Set(Gf.Vec3d(-3, 0, 0))
    describe(s,
        'Animated parent rotation; static child and grandchild meshes inherit '
        'it. A static sibling must get no track.',
        requests=[(1, 24, 1), (1, 24, 4)],
        expect_tracks=mesh_tracks('/World/Parent/Child', 'transform')
            + mesh_tracks('/World/Parent/Child/Inner/Grandchild', 'transform'),
        expect_no_tracks=mesh_tracks('/World/StaticSibling', 'transform')
            + mesh_tracks('/World/Parent/Child', 'points'))
    save(s)


def case_rotation_past_360(out):
    s = new_stage(out, 'rotation_past_360', 1, 60, 30)
    c = cube(s, '/World/Spinner')
    op = c.AddRotateXYZOp()
    for f in frames(1, 60):
        op.Set(Gf.Vec3f(0, 12.0 * (f - 1), 0), f)
    # Eased, reverse direction, translate-then-rotate op order: the shape
    # of the user's example.usda (0 to -720, up to ~36 degrees per frame).
    r = cube(s, '/World/Reverse')
    r.AddTranslateOp().Set(Gf.Vec3d(1.5, 0, 0))
    rop = r.AddRotateXYZOp()
    for f in frames(1, 60):
        u = (f - 1) / 59.0
        ease = 1.0 - (1.0 - u) ** 2  # ease-out
        rop.Set(Gf.Vec3f(0, -720.0 * ease, 0), f)
    describe(s,
        'Euler rotation passing 360 degrees at 12 degrees per frame, and an '
        'eased reverse rotation to -720 (translate then rotate). Values at '
        'sample frames must match. Between samples, matrix tracks '
        'interpolated as TRS take the shortest path, which diverges from '
        'USD\'s linear Euler interpolation once a step exceeds 180 degrees '
        '(stride 16 here).',
        requests=[(1, 60, 1), (1, 60, 4), (1, 60, 16)],
        expect_tracks=mesh_tracks('/World/Spinner', 'transform')
            + mesh_tracks('/World/Reverse', 'transform'),
        known_limitation='TRS shortest-path interpolation between sparse '
            'samples differs from Euler interpolation for steps over 180 '
            'degrees.',
        limitation_checks=['interpolatedMidFrames@stride16'])
    save(s)


def case_sparse_samples(out):
    s = new_stage(out, 'sparse_samples', 1, 50)
    c = cube(s, '/World/Cube')
    op = c.AddTranslateOp()
    for t, x in [(1, 0), (2, 1), (7.5, 3), (50, 10)]:
        op.Set(Gf.Vec3d(x, 0, 0), t)
    describe(s,
        'Sparse and fractional samples (1, 2, 7.5, 50). Requests with stride '
        '1 and 4, and a range entirely between samples, sample USD\'s own '
        'interpolation at the requested frames. Also requests outside the '
        'authored range (held values), and subframe requests at stride 0.25, '
        'one straddling the fractional sample at 7.5.',
        requests=[(1, 50, 1), (1, 50, 4), (10, 20, 1), (60, 70, 1),
                  (1, 3, 0.25), (7, 8, 0.25)],
        expect_tracks=mesh_tracks('/World/Cube', 'transform'))
    save(s)


def case_constant_in_range(out):
    s = new_stage(out, 'constant_in_range', 0, 20)
    moves = cube(s, '/World/MovesThenHolds')
    op = moves.AddTranslateOp()
    for f in frames(0, 4):
        op.Set(Gf.Vec3d(f, 0, 0), f)
    op.Set(Gf.Vec3d(4, 0, 0), 20)
    flat = cube(s, '/World/FlatSamples')
    op2 = flat.AddTranslateOp()
    for f in frames(0, 20):
        op2.Set(Gf.Vec3d(0, 3, 0), f)
    describe(s,
        'Dedupe rule. MovesThenHolds moves during 0-4 and holds from 5: a '
        '[5,10] request must still carry its (constant) value because it '
        'differs from the base at frame 0. FlatSamples has identical samples '
        'equal to the base: it must produce no track in any range.',
        requests=[(0, 20, 1), (5, 10, 1), (0, 4, 1)],
        expect_tracks=mesh_tracks('/World/MovesThenHolds', 'transform'),
        expect_no_tracks=mesh_tracks('/World/FlatSamples', 'transform'))
    save(s)


def case_visibility(out):
    s = new_stage(out, 'visibility', 1, 12)
    blink = cube(s, '/World/Blink')
    vis = blink.CreateVisibilityAttr()
    for f in frames(1, 12):
        vis.Set(UsdGeom.Tokens.invisible if (f // 3) % 2
                else UsdGeom.Tokens.inherited, f)
    group = UsdGeom.Xform.Define(s, '/World/Group')
    gvis = group.CreateVisibilityAttr()
    gvis.Set(UsdGeom.Tokens.inherited, 1)
    gvis.Set(UsdGeom.Tokens.invisible, 6)
    cube(s, '/World/Group/Child')
    describe(s,
        'Visibility toggles on a mesh, and on a parent Xform (child inherits). '
        'Visibility tracks are step-interpolated.',
        requests=[(1, 12, 1), (1, 12, 5)],
        expect_tracks=mesh_tracks('/World/Blink', 'visibility')
            + mesh_tracks('/World/Group/Child', 'visibility'))
    save(s)


def case_primvars(out):
    s = new_stage(out, 'primvars_displayColor', 1, 10)
    specs = [
        ('Constant', UsdGeom.Tokens.constant, 1),
        ('Uniform', UsdGeom.Tokens.uniform, 6),
        ('Vertex', UsdGeom.Tokens.vertex, 8),
        ('FaceVarying', UsdGeom.Tokens.faceVarying, 24),
    ]
    paths = []
    for i, (name, interp, n) in enumerate(specs):
        path = '/World/' + name
        m = cube(s, path)
        m.AddTranslateOp().Set(Gf.Vec3d(2 * i, 0, 0))
        pv = UsdGeom.PrimvarsAPI(m).CreatePrimvar(
            'displayColor', Sdf.ValueTypeNames.Color3fArray, interp)
        for f in frames(1, 10):
            a = (f - 1) / 9.0
            pv.Set(Vt.Vec3fArray(
                [(a, (k % 3) / 2.0, 1 - a) for k in range(n)]), f)
        paths.append(path)
    describe(s,
        'Animated displayColor at constant, uniform, vertex and faceVarying '
        'interpolation. Vertex and faceVarying values go through the base '
        'mesh\'s corner-to-vertex mapping.',
        requests=[(1, 10, 1), (1, 5, 1), (6, 10, 1)],
        expect_tracks=[p + '.primvars:displayColor' for p in paths],
        expect_no_tracks=[p + '.transform' for p in paths])
    save(s)


def case_camera(out):
    s = new_stage(out, 'camera', 1, 24)
    cam = UsdGeom.Camera.Define(s, '/World/Cam')
    t = cam.AddTranslateOp()
    for f in frames(1, 24):
        t.Set(Gf.Vec3d(0, 0, 10 + f), f)
    fl = cam.CreateFocalLengthAttr()
    for f in frames(1, 24):
        fl.Set(35.0 + f, f)
    cam.CreateFocusDistanceAttr().Set(5.0)
    cube(s, '/World/Cube')
    describe(s,
        'Camera with animated translation and focalLength; focusDistance is '
        'static.',
        requests=[(1, 24, 1), (1, 12, 1), (13, 24, 1)],
        expect_tracks=['/World/Cam.transform', '/World/Cam.focalLength'],
        expect_no_tracks=['/World/Cam.focusDistance',
                          '/World/Cube.transform'])
    save(s)


def case_lights(out):
    s = new_stage(out, 'lights', 1, 24)
    sphere = UsdLux.SphereLight.Define(s, '/World/Bulb')
    i = sphere.CreateIntensityAttr()
    c = sphere.CreateColorAttr()
    t = sphere.AddTranslateOp()
    for f in frames(1, 24):
        i.Set(10.0 * f, f)
        c.Set(Gf.Vec3f(1, f / 24.0, 0), f)
        t.Set(Gf.Vec3d(math.sin(f), 2, 0), f)
    UsdLux.DistantLight.Define(s, '/World/Sun').CreateIntensityAttr(3.0)
    cube(s, '/World/Cube')
    describe(s,
        'Sphere light with animated intensity, color and translation; a '
        'static distant light.',
        requests=[(1, 24, 1)],
        expect_tracks=['/World/Bulb.intensity', '/World/Bulb.color',
                       '/World/Bulb.transform'],
        expect_no_tracks=['/World/Sun.intensity', '/World/Sun.transform'])
    save(s)


def case_material(out):
    s = new_stage(out, 'material', 1, 24)
    mat = UsdShade.Material.Define(s, '/World/Looks/Mat')
    sh = UsdShade.Shader.Define(s, '/World/Looks/Mat/Surface')
    sh.CreateIdAttr('UsdPreviewSurface')
    dc = sh.CreateInput('diffuseColor', Sdf.ValueTypeNames.Color3f)
    for f in frames(1, 24):
        dc.Set(Gf.Vec3f(f / 24.0, 0.2, 0.2), f)
    sh.CreateInput('roughness', Sdf.ValueTypeNames.Float).Set(0.4)
    mat.CreateSurfaceOutput().ConnectToSource(
        sh.ConnectableAPI(), 'surface')
    m = cube(s, '/World/Cube')
    UsdShade.MaterialBindingAPI.Apply(m.GetPrim()).Bind(mat)
    describe(s,
        'UsdPreviewSurface with animated diffuseColor; roughness is static.',
        requests=[(1, 24, 1)],
        expect_tracks=['/World/Looks/Mat.params:diffuseColor'],
        expect_no_tracks=['/World/Looks/Mat.params:roughness'])
    save(s)


def _point_instancer(s, path, n):
    pi = UsdGeom.PointInstancer.Define(s, path)
    quad(s, path + '/Protos/Quad')
    pi.CreatePrototypesRel().SetTargets([Sdf.Path(path + '/Protos/Quad')])
    pi.CreateProtoIndicesAttr(Vt.IntArray([0] * n))
    return pi


def case_point_instancer(out):
    s = new_stage(out, 'point_instancer', 1, 24)
    n = 5
    pi = _point_instancer(s, '/World/PI', n)
    pos = pi.CreatePositionsAttr()
    ori = pi.CreateOrientationsAttr()
    for f in frames(1, 24):
        pos.Set(Vt.Vec3fArray(
            [(2 * k, math.sin(0.3 * f + k), 0) for k in range(n)]), f)
        q = Gf.Rotation(Gf.Vec3d(0, 0, 1), 10.0 * f).GetQuat()
        ori.Set(Vt.QuathArray([Gf.Quath(q)] * n), f)
    describe(s,
        'Point instancer with animated positions and orientations. Produces '
        'an instanceTransforms track on the prototype mesh.',
        requests=[(1, 24, 1), (1, 24, 3)],
        expect_tracks=['/World/PI/Protos/Quad.instanceTransforms'])
    save(s)


def case_point_instancer_invisible_ids(out):
    s = new_stage(out, 'point_instancer_invisibleIds', 1, 12)
    n = 6
    pi = _point_instancer(s, '/World/PI', n)
    pi.CreatePositionsAttr(Vt.Vec3fArray([(2 * k, 0, 0) for k in range(n)]))
    inv = pi.CreateInvisibleIdsAttr()
    for f in frames(1, 12):
        inv.Set(Vt.Int64Array(list(range(0, f % n))), f)
    describe(s,
        'Animated invisibleIds: the number of drawn instances changes per '
        'frame, so instanceTransforms/instanceIndices change length. Open '
        'design question (see plan). If unsupported, the implementation must '
        'detect it, warn, and this case becomes a documented limitation.',
        requests=[(1, 12, 1)],
        expect_tracks=['/World/PI/Protos/Quad.instanceTransforms',
                       '/World/PI/Protos/Quad.instanceIndices'])
    save(s)


def case_native_instancing(out):
    s = new_stage(out, 'native_instancing', 1, 24)
    proto = s.CreateClassPrim('/Protos/Widget')
    proto.SetTypeName('Xform')
    spin = UsdGeom.Xform.Define(s, '/Protos/Widget/Spin')
    r = spin.AddRotateZOp()
    for f in frames(1, 24):
        r.Set(15.0 * f, f)
    quad(s, '/Protos/Widget/Spin/Blade')
    for k in range(3):
        inst = UsdGeom.Xform.Define(s, '/World/Widget%d' % k)
        inst.GetPrim().GetReferences().AddInternalReference('/Protos/Widget')
        inst.GetPrim().SetInstanceable(True)
        t = inst.AddTranslateOp()
        if k == 0:
            for f in frames(1, 24):
                t.Set(Gf.Vec3d(0, 0.1 * f, 0), f)
        else:
            t.Set(Gf.Vec3d(3 * k, 0, 0))
    describe(s,
        'Native instancing: animation inside the prototype (affects all '
        'instances) plus an animated transform on one instanceable prim. '
        'Compared via instance origin paths.',
        requests=[(1, 24, 1)],
        expect_tracks=[])  # ids are prototype-dependent; harness uses origins
    save(s)


def case_vertex_anim(out):
    s = new_stage(out, 'vertex_anim', 1, 12)
    m = cube(s, '/World/Wobble')
    pts = m.GetPointsAttr()
    base = list(pts.Get())
    for f in frames(1, 12):
        k = 1.0 + 0.1 * math.sin(f)
        pts.Set(Vt.Vec3fArray([(x * k, y, z) for x, y, z in base]), f)
    static = cube(s, '/World/Static')
    static.AddTranslateOp().Set(Gf.Vec3d(3, 0, 0))
    describe(s,
        'Animated points, no authored normals, faceVarying st. Unrefined '
        'meshes without authored normals carry no normals (the client '
        'computes them), so only points animate. The animated mesh is '
        'excluded from welding; the static mesh still welds.',
        requests=[(1, 12, 1), (1, 6, 1), (7, 12, 1)],
        expect_tracks=mesh_tracks('/World/Wobble', 'points'),
        expect_no_tracks=mesh_tracks('/World/Static', 'points', 'normals'))
    save(s)


def case_subdiv_vertex_anim(out):
    s = new_stage(out, 'subdiv_vertex_anim', 1, 8)
    m = cube(s, '/World/Blob', subdiv=UsdGeom.Tokens.catmullClark)
    pts = m.GetPointsAttr()
    base = list(pts.Get())
    for f in frames(1, 8):
        k = 1.0 + 0.2 * math.sin(f)
        pts.Set(Vt.Vec3fArray([(x, y * k, z) for x, y, z in base]), f)
    describe(s,
        'Catmull-Clark mesh with animated points rendered at refineLevel 1: '
        'refined points and normals are produced per frame.',
        requests=[(1, 8, 1)],
        expect_tracks=mesh_tracks('/World/Blob', 'points', 'normals'),
        render_settings={'refineLevel': 1})
    save(s)


def case_topology_change(out):
    s = new_stage(out, 'topology_change', 1, 20)
    m = UsdGeom.Mesh.Define(s, '/World/Morph')
    m.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.none)
    p, c, i = (m.CreatePointsAttr(), m.CreateFaceVertexCountsAttr(),
               m.CreateFaceVertexIndicesAttr())
    p.Set(Vt.Vec3fArray([(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]), 1)
    c.Set(Vt.IntArray([4]), 1)
    i.Set(Vt.IntArray([0, 1, 2, 3]), 1)
    p.Set(Vt.Vec3fArray(
        [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (2, 0, 0)]), 10)
    c.Set(Vt.IntArray([4, 3]), 10)
    i.Set(Vt.IntArray([0, 1, 2, 3, 1, 4, 2]), 10)
    describe(s,
        'Topology changes at frame 10. Unsupported in v1: the implementation '
        'warns once, holds first-frame topology, and emits no track that '
        'would change vertex count.',
        requests=[(1, 20, 1)],
        expect_no_tracks=mesh_tracks('/World/Morph', 'points'))
    save(s)


def case_hierarchical_primvars_visibility(out):
    s = new_stage(out, 'hierarchical_primvars_visibility', 1, 12)
    tinted = UsdGeom.Xform.Define(s, '/World/Tinted')
    pv = UsdGeom.PrimvarsAPI(tinted).CreatePrimvar(
        'displayColor', Sdf.ValueTypeNames.Color3fArray,
        UsdGeom.Tokens.constant)
    for f in frames(1, 12):
        pv.Set(Vt.Vec3fArray([(f / 12.0, 0.5, 0.5)]), f)
    cube(s, '/World/Tinted/Inherits')
    UsdGeom.Xform.Define(s, '/World/Tinted/Sub')
    cube(s, '/World/Tinted/Sub/DeepInherits')
    own = cube(s, '/World/Tinted/Overrides')
    UsdGeom.PrimvarsAPI(own).CreatePrimvar(
        'displayColor', Sdf.ValueTypeNames.Color3fArray,
        UsdGeom.Tokens.constant).Set(Vt.Vec3fArray([(0, 1, 0)]))

    outer = UsdGeom.Xform.Define(s, '/World/Outer')
    ov = outer.CreateVisibilityAttr()
    inner = UsdGeom.Xform.Define(s, '/World/Outer/Inner')
    iv = inner.CreateVisibilityAttr()
    for f in frames(1, 12):
        ov.Set(UsdGeom.Tokens.invisible if 4 <= f <= 6
               else UsdGeom.Tokens.inherited, f)
        iv.Set(UsdGeom.Tokens.invisible if 8 <= f <= 10
               else UsdGeom.Tokens.inherited, f)
    cube(s, '/World/Outer/Inner/Leaf')
    hidden = cube(s, '/World/Outer/Hidden')
    hidden.CreateVisibilityAttr(UsdGeom.Tokens.invisible)
    describe(s,
        'Inherited animation other than transforms. A constant displayColor '
        'animated on an Xform is inherited by descendant meshes, except one '
        'that authors its own. Visibility toggles on two nested Xforms '
        'combine on a leaf mesh; a statically invisible mesh under an '
        'animated parent stays invisible, so it must get no track.',
        requests=[(1, 12, 1), (1, 12, 4)],
        expect_tracks=['/World/Tinted/Inherits.primvars:displayColor',
                       '/World/Tinted/Sub/DeepInherits.primvars:displayColor',
                       '/World/Outer/Inner/Leaf.visibility'],
        expect_no_tracks=['/World/Tinted/Overrides.primvars:displayColor',
                          '/World/Outer/Hidden.visibility'])
    save(s)


def case_point_instancer_nested(out):
    s = new_stage(out, 'point_instancer_nested', 1, 24)
    # A native-instancing prototype with internal animation.
    proto = s.CreateClassPrim('/Protos/Fan')
    proto.SetTypeName('Xform')
    spin = UsdGeom.Xform.Define(s, '/Protos/Fan/Spin')
    r = spin.AddRotateZOp()
    for f in frames(1, 24):
        r.Set(15.0 * f, f)
    quad(s, '/Protos/Fan/Spin/Blade')

    n = 3
    pi = UsdGeom.PointInstancer.Define(s, '/World/PI')
    # Prototype 0: animation inside a point-instancer prototype.
    wob = UsdGeom.Xform.Define(s, '/World/PI/Protos/Wobbler')
    w = wob.AddRotateXOp()
    for f in frames(1, 24):
        w.Set(10.0 * math.sin(0.5 * f), f)
    quad(s, '/World/PI/Protos/Wobbler/Plate')
    # Prototype 1: a native instance (with internal animation) inside a
    # point-instancer prototype.
    holder = UsdGeom.Xform.Define(s, '/World/PI/Protos/FanHolder')
    fan = UsdGeom.Xform.Define(s, '/World/PI/Protos/FanHolder/Fan')
    fan.GetPrim().GetReferences().AddInternalReference('/Protos/Fan')
    fan.GetPrim().SetInstanceable(True)
    pi.CreatePrototypesRel().SetTargets([wob.GetPath(), holder.GetPath()])
    pi.CreateProtoIndicesAttr(Vt.IntArray([0, 1] * n))
    pos = pi.CreatePositionsAttr()
    for f in frames(1, 24):
        pos.Set(Vt.Vec3fArray(
            [(2 * k, 0.1 * f * (k % 2), 0) for k in range(2 * n)]), f)
    describe(s,
        'Point instancer whose prototypes contain animation: one with an '
        'animated Xform inside the prototype, one holding a native instance '
        'whose prototype is itself animated (nested instancing), plus '
        'animated positions. Compared as per-drawn-instance world matrices.',
        requests=[(1, 24, 1), (1, 24, 4)])
    save(s)


def case_spline_discontinuity(out):
    s = new_stage(out, 'spline_discontinuity', 1, 24)
    m = cube(s, '/World/Jumper')
    rz = m.AddRotateZOp()
    sp = Ts.Spline('float')
    sp.SetKnot(Ts.Knot(typeName='float', time=1, value=0,
                       nextInterp=Ts.InterpLinear))
    # Dual-valued knot: approaches 90 from the left, jumps to 180 at 12.
    sp.SetKnot(Ts.Knot(typeName='float', time=12, preValue=90, value=180,
                       nextInterp=Ts.InterpLinear))
    sp.SetKnot(Ts.Knot(typeName='float', time=24, value=200,
                       nextInterp=Ts.InterpLinear))
    rz.GetAttr().SetSpline(sp)
    bulb = UsdLux.SphereLight.Define(s, '/World/Bulb')
    isp = Ts.Spline('float')
    isp.SetKnot(Ts.Knot(typeName='float', time=1, value=10,
                        nextInterp=Ts.InterpLinear))
    isp.SetKnot(Ts.Knot(typeName='float', time=8, preValue=20, value=5,
                        nextInterp=Ts.InterpHeld))
    isp.SetKnot(Ts.Knot(typeName='float', time=16, value=50,
                        nextInterp=Ts.InterpLinear))
    bulb.CreateIntensityAttr().SetSpline(isp)
    describe(s,
        'Dual-valued spline knots (value jumps at a knot), on rotateZ and on '
        'light intensity, plus a held segment. Integer and subframe samples '
        'must match USD exactly, including on either side of the jump. '
        'Interpolating across a jump between sparse samples cannot '
        'reproduce it, so mid-frame checks at stride 4 are a limitation.',
        requests=[(1, 24, 1), (11, 13, 0.25), (7, 9, 0.25), (1, 24, 4)],
        expect_tracks=['/World/Jumper.transform', '/World/Bulb.intensity'],
        known_limitation='Linear interpolation between sparse samples '
            'cannot represent a discontinuity between them.',
        limitation_checks=['interpolatedMidFrames@stride4'])
    save(s)


def _spline(type_name, knots, interp=Ts.InterpCurve, post_extrap=None):
    sp = Ts.Spline(type_name)
    for t, v in knots:
        sp.SetKnot(Ts.Knot(typeName=type_name, time=t, value=v,
                           nextInterp=interp))
    if post_extrap is not None:
        sp.SetPostExtrapolation(Ts.Extrapolation(post_extrap))
    return sp


def case_splines(out):
    s = new_stage(out, 'splines', 1, 30)
    m = cube(s, '/World/Spinner')
    rz = m.AddRotateZOp()  # float
    rz.GetAttr().SetSpline(_spline('float', [(1, 0), (12, 180), (24, 90)]))
    flat = cube(s, '/World/Flat')
    fz = flat.AddRotateZOp(opSuffix='flat')
    fz.GetAttr().SetSpline(
        _spline('float', [(1, 30), (24, 30)], interp=Ts.InterpHeld))
    cam = UsdGeom.Camera.Define(s, '/World/Cam')
    cam.CreateFocalLengthAttr().SetSpline(
        _spline('float', [(1, 35), (10, 50), (20, 50)],
                interp=Ts.InterpHeld))
    bulb = UsdLux.SphereLight.Define(s, '/World/Bulb')
    bulb.CreateIntensityAttr().SetSpline(
        _spline('float', [(1, 0), (5, 100), (10, 0)],
                interp=Ts.InterpLinear, post_extrap=Ts.ExtrapLoopRepeat))
    describe(s,
        'Splines on scalar attributes: bezier rotateZ, held focalLength, '
        'linear intensity with loop-repeat post-extrapolation (range runs '
        'past the last knot). A flat spline is reported time-varying by USD '
        'but equals the base, so it must produce no track.',
        requests=[(1, 30, 1), (1, 30, 5), (11, 30, 1)],
        expect_tracks=['/World/Spinner.transform', '/World/Cam.focalLength',
                       '/World/Bulb.intensity'],
        expect_no_tracks=['/World/Flat.transform'])
    save(s)


def case_value_clips(out):
    clip_dir = os.path.join(out, 'value_clips')
    os.makedirs(clip_dir, exist_ok=True)
    clip_paths = []
    for k in range(2):
        name = 'clip%d.usda' % k
        layer = Sdf.Layer.CreateNew(os.path.join(clip_dir, name))
        cs = Usd.Stage.Open(layer)
        x = UsdGeom.Xform.Define(cs, '/Model')
        op = x.AddTranslateOp()
        for f in frames(1, 10):
            op.Set(Gf.Vec3d(f + 10 * k, 0, 0), f)
        layer.Save()
        clip_paths.append('./value_clips/' + name)

    s = new_stage(out, 'value_clips', 1, 20)
    model = UsdGeom.Xform.Define(s, '/World/Model')
    model.AddTranslateOp()  # declares the op order; values come from clips
    cube(s, '/World/Model/Cube')
    clips = Usd.ClipsAPI(model.GetPrim())
    clips.SetClipAssetPaths(Sdf.AssetPathArray(clip_paths))
    clips.SetClipPrimPath('/Model')
    clips.SetClipActive([(1, 0), (11, 1)])
    clips.SetClipTimes([(1, 1), (10, 10), (11, 1), (20, 10)])
    manifest = Usd.ClipsAPI.GenerateClipManifestFromLayers(
        [Sdf.Layer.FindOrOpen(os.path.join(out, p)) for p in clip_paths],
        '/Model')
    manifest_path = os.path.join(clip_dir, 'manifest.usda')
    manifest.Export(manifest_path)
    clips.SetClipManifestAssetPath('./value_clips/manifest.usda')
    describe(s,
        'Animation supplied by two value clips (switch at frame 11). The '
        'request range spans the clip boundary.',
        requests=[(1, 20, 1), (8, 14, 1)],
        expect_tracks=mesh_tracks('/World/Model/Cube', 'transform'))
    save(s)


def case_skel_simple(out):
    s = new_stage(out, 'skel_simple', 1, 24)
    root = UsdSkel.Root.Define(s, '/World/Arm')
    skel = UsdSkel.Skeleton.Define(s, '/World/Arm/Skel')
    joints = ['root', 'root/elbow']
    skel.CreateJointsAttr(Vt.TokenArray(joints))
    bind = Vt.Matrix4dArray([
        Gf.Matrix4d(1), Gf.Matrix4d(1).SetTranslate(Gf.Vec3d(0, 1, 0))])
    skel.CreateBindTransformsAttr(bind)
    skel.CreateRestTransformsAttr(Vt.Matrix4dArray([
        Gf.Matrix4d(1), Gf.Matrix4d(1).SetTranslate(Gf.Vec3d(0, 1, 0))]))

    anim = UsdSkel.Animation.Define(s, '/World/Arm/Skel/Anim')
    anim.CreateJointsAttr(Vt.TokenArray(joints))
    anim.CreateTranslationsAttr(
        Vt.Vec3fArray([(0, 0, 0), (0, 1, 0)]))
    anim.CreateScalesAttr(Vt.Vec3hArray([(1, 1, 1), (1, 1, 1)]))
    rots = anim.CreateRotationsAttr()
    for f in frames(1, 24):
        q = Gf.Quatf(Gf.Rotation(Gf.Vec3d(0, 0, 1),
                                 90.0 * (f - 1) / 23).GetQuat())
        rots.Set(Vt.QuatfArray([Gf.Quatf(1), q]), f)
    UsdSkel.BindingAPI.Apply(skel.GetPrim()).CreateAnimationSourceRel() \
        .SetTargets([anim.GetPath()])

    mesh = UsdGeom.Mesh.Define(s, '/World/Arm/Geom')
    mesh.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.none)
    rows = [0.0, 0.5, 1.0, 1.5, 2.0]
    pts = []
    for y in rows:
        pts += [(-0.2, y, 0), (0.2, y, 0)]
    mesh.CreatePointsAttr(Vt.Vec3fArray(pts))
    nq = len(rows) - 1
    mesh.CreateFaceVertexCountsAttr(Vt.IntArray([4] * nq))
    idx = []
    for r in range(nq):
        a = 2 * r
        idx += [a, a + 1, a + 3, a + 2]
    mesh.CreateFaceVertexIndicesAttr(Vt.IntArray(idx))
    binding = UsdSkel.BindingAPI.Apply(mesh.GetPrim())
    binding.CreateSkeletonRel().SetTargets([skel.GetPath()])
    ji, jw = [], []
    for y in rows:
        w1 = min(max(y - 0.5, 0.0), 1.0)  # blend across the elbow
        for _ in range(2):
            ji += [0, 1]
            jw += [1.0 - w1, w1]
    binding.CreateJointIndicesPrimvar(False, 2).Set(Vt.IntArray(ji))
    binding.CreateJointWeightsPrimvar(False, 2).Set(Vt.FloatArray(jw))
    binding.CreateGeomBindTransformAttr(Gf.Matrix4d(1))
    describe(s,
        'Minimal two-joint UsdSkel arm with blended weights. In stages 0-2 '
        'skinning runs on the CPU, so this is vertex animation: points '
        'tracks, welding excluded. Committed stand-in for the Pixar assets.',
        requests=[(1, 24, 1), (1, 24, 6)],
        expect_tracks=mesh_tracks('/World/Arm/Geom', 'points'))
    save(s)


CASES = [
    case_static,
    case_canonical_default_and_samples,
    case_canonical_late_start,
    case_canonical_no_start,
    case_xform_hierarchy,
    case_rotation_past_360,
    case_sparse_samples,
    case_constant_in_range,
    case_visibility,
    case_primvars,
    case_hierarchical_primvars_visibility,
    case_camera,
    case_lights,
    case_material,
    case_point_instancer,
    case_point_instancer_invisible_ids,
    case_point_instancer_nested,
    case_native_instancing,
    case_vertex_anim,
    case_subdiv_vertex_anim,
    case_topology_change,
    case_splines,
    case_spline_discontinuity,
    case_value_clips,
    case_skel_simple,
]


def main(argv):
    out = argv[1] if len(argv) > 1 else os.path.join(HERE, 'assets')
    # Regenerate from scratch so removed cases don't leave stale files.
    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(out)
    for case in CASES:
        before = set(os.listdir(out))
        case(out)
        for f in sorted(set(os.listdir(out)) - before):
            print('wrote', f)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
