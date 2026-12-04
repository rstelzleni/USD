#
# FROZEN. Part of the animation test harness; see HARNESS.md.
#
# H0: the harness checks itself before checking the implementation.
#  - reference interpolation and track evaluation on synthetic data
#  - oracle + comparison mutation tests on real renders: each deliberate
#    corruption of a snapshot must be detected
# Uses only render_base (pre-animation API), so it runs at every stage.

from pxr import Gf

from hpanim_snapshot import close, evaluate, interp_matrix


def _rot_y(deg):
    return Gf.Matrix4d(1).SetRotate(Gf.Rotation(Gf.Vec3d(0, 1, 0), deg))


def _angle_y(m):
    r = Gf.Transform(m).GetRotation()
    axis, angle = r.GetAxis(), r.GetAngle()
    return angle if axis[1] >= 0 else -angle


def unit_tests():
    msgs = []

    def expect(cond, what):
        if not cond:
            msgs.append(what)

    # Held extrapolation, exact hits, step and linear.
    f, v = [1.0, 3.0, 5.0], [0.0, 10.0, 30.0]
    expect(evaluate(f, v, 'linear', 0.0) == 0.0, 'held before first sample')
    expect(evaluate(f, v, 'linear', 9.0) == 30.0, 'held after last sample')
    expect(evaluate(f, v, 'linear', 3.0) == 10.0, 'exact sample hit')
    expect(close(evaluate(f, v, 'linear', 4.0), 20.0), 'linear midpoint')
    expect(evaluate(f, v, 'step', 4.9) == 10.0, 'step holds previous')
    expect(evaluate([2.0], [7.0], 'linear', 100.0) == 7.0,
           'single-sample track')
    # Vectors and arrays interpolate per component.
    expect(close(evaluate([0.0, 1.0], [(0.0, 0.0), (2.0, 4.0)], 'linear',
                          0.25), (0.5, 1.0)), 'vector lerp')
    expect(close(evaluate([0.0, 1.0], [[(0.0,)], [(4.0,)]], 'linear', 0.5),
                 [(2.0,)]), 'array lerp')
    # TRS interpolation: rotation by slerp, not element-wise lerp.
    m = interp_matrix(_rot_y(0), _rot_y(90), 0.5)
    expect(close(m, _rot_y(45)), 'TRS slerp midpoint is a 45 degree turn')
    expect(abs(Gf.Vec3d(m.TransformDir(Gf.Vec3d(1, 0, 0))).GetLength() - 1)
           < 1e-9, 'TRS interpolation preserves length (no shrink)')
    # Shortest path: 350 -> 10 passes through 0, not 180.
    m = interp_matrix(_rot_y(350), _rot_y(10), 0.5)
    expect(abs(_angle_y(m)) < 1e-6, 'shortest-path slerp through 0')
    # Translation and scale lerp.
    a = Gf.Matrix4d(1).SetScale(Gf.Vec3d(1, 1, 1)) * \
        Gf.Matrix4d(1).SetTranslate(Gf.Vec3d(0, 0, 0))
    b = Gf.Matrix4d(1).SetScale(Gf.Vec3d(3, 3, 3)) * \
        Gf.Matrix4d(1).SetTranslate(Gf.Vec3d(4, 0, 0))
    m = interp_matrix(a, b, 0.5)
    expect(close(m, Gf.Matrix4d(1).SetScale(Gf.Vec3d(2, 2, 2)) *
                 Gf.Matrix4d(1).SetTranslate(Gf.Vec3d(2, 0, 0))),
           'TRS translation/scale lerp')
    # Tolerances.
    expect(close(1.0, 1.0 + 5e-7), 'float within tolerance')
    expect(not close(1.0, 1.001), 'float outside tolerance')
    expect(not close([1.0], [1.0, 2.0]), 'length mismatch fails')
    expect(not close(True, False), 'bool exact')
    return msgs


def mutation_tests(assets):
    """Corrupt real snapshots; the oracle and the snapshot comparison
    must both notice. Returns messages for mutations that went
    undetected."""
    import hpanim_adapter as adapter
    from hpanim_checks import (_earliest_authored, compare_snapshots,
                               oracle_messages)
    from hpanim_snapshot import snapshot

    shift = Gf.Matrix4d(1).SetTranslate(Gf.Vec3d(0, 0.01, 0))

    def transform(p):
        p['transform'] = p['transform'] * shift

    def visibility(p):
        p['visibility'] = not p['visibility']

    def instance(p):
        p['instanceTransforms'] = [p['instanceTransforms'][0] * shift] + \
            p['instanceTransforms'][1:]

    def drop_instance(p):
        p['instanceTransforms'] = p['instanceTransforms'][1:]
        p['instanceIndices'] = p['instanceIndices'][1:]

    def display_color(p):
        v = p['primvars:displayColor']
        if isinstance(v, list):
            p['primvars:displayColor'] = [(c[0] + 0.05,) + tuple(c[1:])
                                          for c in v]
        else:  # constant: a single value
            p['primvars:displayColor'] = (v[0] + 0.05,) + tuple(v[1:])

    def points(p):
        p['points'] = [(x + 0.01, y, z) for x, y, z in p['points']]

    def focal(p):
        p['focalLength'] = p['focalLength'] * 1.01

    def intensity(p):
        p['intensity'] = p['intensity'] * 1.01 + 0.01

    def param(p):
        v = p['params:diffuseColor']
        p['params:diffuseColor'] = (v[0] + 0.05,) + tuple(v[1:])

    cases = [
        ('xform_hierarchy', '/World/Parent/Child', transform),
        ('visibility', '/World/Group/Child', visibility),
        ('hierarchical_primvars_visibility',
         '/World/Tinted/Sub/DeepInherits', display_color),
        ('primvars_displayColor', '/World/FaceVarying', display_color),
        ('skel_simple', '/World/Arm/Geom', points),
        ('camera', '/World/Cam', focal),
        ('lights', '/World/Bulb', intensity),
        ('material', '/World/Looks/Mat', param),
        ('point_instancer', '/World/PI/Protos/Quad', instance),
        ('point_instancer', '/World/PI/Protos/Quad', drop_instance),
        ('native_instancing', '/World/Widget0/Spin/Blade', instance),
        ('point_instancer_nested',
         '/World/PI/Protos/FanHolder/Fan/Spin/Blade', instance),
    ]
    by_name = {a.name: a for a in assets}
    msgs = []
    for name, oid, mutate in cases:
        asset = by_name.get(name)
        if asset is None:
            continue
        stage = asset.stage()
        t = _earliest_authored(stage)
        t = 1.0 if t is None else t
        snap = snapshot(adapter.render_base(asset.stage(), asset.refine,
                                            'welded'))
        if oracle_messages(stage, snap, t, asset.refine):
            msgs.append('%s: unmutated base disagrees with the oracle' % name)
            continue
        bad = snap.copy()
        mutate(bad.objects[oid])
        if not oracle_messages(stage, bad, t, asset.refine):
            msgs.append('oracle missed %s on %s %s' % (
                mutate.__name__, name, oid))
        if not compare_snapshots(snap, bad)[0]:
            msgs.append('comparison missed %s on %s %s' % (
                mutate.__name__, name, oid))
    return msgs
