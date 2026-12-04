#
# FROZEN. Part of the animation test harness; see HARNESS.md.
#
# Expected values computed from USD APIs only. Nothing here touches
# HydraPassthrough. Each function returns None when the oracle has no
# opinion (the property isn't covered), so callers skip it.

from pxr import Gf, Usd, UsdGeom, UsdLux, UsdShade, UsdSkel

from hpanim_snapshot import plain


def tc(t):
    return Usd.TimeCode(t)


def canonical_time(stage):
    """startTimeCode when authored, else EarliestTime (plan, 'Base render
    and canonical time')."""
    if stage.GetRootLayer().HasStartTimeCode():
        return Usd.TimeCode(stage.GetStartTimeCode())
    return Usd.TimeCode.EarliestTime()


def _attr_first_time(attr):
    if attr.HasSpline():
        knots = attr.GetSpline().GetKnots()
        # KnotMap iterates as knot times.
        times = [float(k) if isinstance(k, (int, float)) else k.GetTime()
                 for k in knots]
        return min(times) if times else None
    samples = attr.GetTimeSamples()
    return samples[0] if samples else None


def canonical_matches_earliest(stage):
    """True if evaluating at the canonical time gives the same values as
    EarliestTime (the pre-change behaviour), so the baseline applies."""
    if not stage.GetRootLayer().HasStartTimeCode():
        return True
    start = stage.GetStartTimeCode()
    for prim in stage.TraverseAll():
        for attr in prim.GetAttributes():
            first = _attr_first_time(attr)
            if first is not None and first < start:
                return False
    for proto in stage.GetPrototypes():
        for prim in Usd.PrimRange(proto):
            for attr in prim.GetAttributes():
                first = _attr_first_time(attr)
                if first is not None and first < start:
                    return False
    return True


def _skel_bound(prim):
    return UsdSkel.BindingAPI(prim).GetJointIndicesPrimvar().IsDefined()


def is_vertex_animated(stage, oid):
    """Points, normals or non-constant primvars may vary over time, or the
    mesh is skinned (skinned on the CPU in stages 0-2)."""
    prim = stage.GetPrimAtPath(oid)
    if not prim or not prim.IsA(UsdGeom.Mesh):
        return False
    if _skel_bound(prim):
        return True
    mesh = UsdGeom.Mesh(prim)
    for attr in (mesh.GetPointsAttr(), mesh.GetNormalsAttr()):
        if attr and attr.ValueMightBeTimeVarying():
            return True
    for pv in UsdGeom.PrimvarsAPI(prim).GetPrimvarsWithValues():
        if pv.GetInterpolation() != UsdGeom.Tokens.constant and \
                pv.GetAttr().ValueMightBeTimeVarying():
            return True
    return False


# ---------------------------------------------------------------------------
# point instancers

def _enclosing_point_instancer(stage, prim):
    """(instancer, prototype root prim, prototype index) for a prim (or
    instance proxy) under a point instancer prototype, else None."""
    p = prim
    while p and not p.IsPseudoRoot():
        parent = p.GetParent()
        while parent and not parent.IsPseudoRoot():
            if parent.IsA(UsdGeom.PointInstancer):
                pi = UsdGeom.PointInstancer(parent)
                targets = pi.GetPrototypesRel().GetTargets()
                if p.GetPath() in targets:
                    return pi, p, targets.index(p.GetPath())
                break
            parent = parent.GetParent()
        p = p.GetParent()
    return None


def _relative_to_proto(prim, proto_root, t):
    """Transform of prim relative to the prototype root's parent, i.e.
    including the prototype root's own transform."""
    cache = UsdGeom.XformCache(t)
    rel, _ = cache.ComputeRelativeTransform(prim, proto_root)
    root_local, _ = cache.GetLocalTransformation(proto_root)
    return rel * root_local


def point_instance_worlds(stage, oid, t):
    """{('pi', index): world} for a mesh under a point instancer prototype
    (not nested in a native instance), or None if not applicable."""
    prim = stage.GetPrimAtPath(oid)
    if not prim:
        return None
    found = _enclosing_point_instancer(stage, prim)
    if not found:
        return None
    pi, proto_root, proto_index = found
    time = tc(t)
    inst = pi.ComputeInstanceTransformsAtTime(
        time, time, UsdGeom.PointInstancer.ExcludeProtoXform,
        UsdGeom.PointInstancer.IgnoreMask)
    mask = pi.ComputeMaskAtTime(time)
    proto_indices = pi.GetProtoIndicesAttr().Get(time) or []
    l2w = UsdGeom.XformCache(time).GetLocalToWorldTransform(pi.GetPrim())
    rel = _relative_to_proto(prim, proto_root, time)
    out = {}
    for i, xf in enumerate(inst):
        if i >= len(proto_indices) or proto_indices[i] != proto_index:
            continue
        if mask and not mask[i]:
            continue
        out[('pi', i)] = rel * xf * l2w
    return out


# ---------------------------------------------------------------------------
# per-property oracles

def mesh_transform(stage, oid, t):
    prim = stage.GetPrimAtPath(oid)
    if not prim or _enclosing_point_instancer(stage, prim):
        return None
    if prim.IsInstanceProxy():
        return None  # drawn-instance comparison covers this
    return UsdGeom.XformCache(tc(t)).GetLocalToWorldTransform(prim)


def proxy_world(stage, path, t):
    prim = stage.GetPrimAtPath(path)
    if not prim:
        return None
    return UsdGeom.XformCache(tc(t)).GetLocalToWorldTransform(prim)


def visibility(stage, oid, t):
    prim = stage.GetPrimAtPath(oid)
    if not prim or not prim.IsA(UsdGeom.Imageable):
        return None
    return UsdGeom.Imageable(prim).ComputeVisibility(tc(t)) != \
        UsdGeom.Tokens.invisible


def display_color(stage, oid, t):
    """(interpolation, value) using primvar inheritance, or None."""
    prim = stage.GetPrimAtPath(oid)
    if not prim:
        return None
    pv = UsdGeom.PrimvarsAPI(prim).FindPrimvarWithInheritance('displayColor')
    if not pv or not pv.HasValue():
        return None
    return pv.GetInterpolation(), plain(pv.ComputeFlattened(tc(t)))


def points(stage, oid, t):
    """Object-space points for unrefined meshes: authored points, or CPU
    skinned points for skel-bound meshes whose skeleton shares the mesh's
    space (true for skel_simple). None otherwise."""
    prim = stage.GetPrimAtPath(oid)
    if not prim or not prim.IsA(UsdGeom.Mesh):
        return None
    mesh = UsdGeom.Mesh(prim)
    time = tc(t)
    pts = mesh.GetPointsAttr().Get(time)
    if pts is None:
        return None
    if not _skel_bound(prim):
        return plain(pts)
    root = UsdSkel.Root.Find(prim)
    if not root:
        return None
    cache = UsdSkel.Cache()
    cache.Populate(root, Usd.PrimDefaultPredicate)
    query = cache.GetSkinningQuery(prim)
    binding = UsdSkel.BindingAPI(prim)
    targets = binding.GetSkeletonRel().GetTargets()
    if not targets:
        return None
    skel = UsdSkel.Skeleton(stage.GetPrimAtPath(targets[0]))
    skel_query = cache.GetSkelQuery(skel)
    xforms = skel_query.ComputeSkinningTransforms(time)
    if not query.ComputeSkinnedPoints(xforms, pts, time):
        return None
    cache_x = UsdGeom.XformCache(time)
    skel_l2w = cache_x.GetLocalToWorldTransform(skel.GetPrim())
    mesh_l2w = cache_x.GetLocalToWorldTransform(prim)
    if any(abs(skel_l2w[r][c] - mesh_l2w[r][c]) > 1e-9
           for r in range(4) for c in range(4)):
        return None  # spaces differ; not covered by this oracle
    return plain(pts)


def camera(stage, oid, t):
    prim = stage.GetPrimAtPath(oid)
    if not prim or not prim.IsA(UsdGeom.Camera):
        return None
    time = tc(t)
    cam = UsdGeom.Camera(prim)
    gf = cam.GetCamera(time)
    unit = Gf.Camera.FOCAL_LENGTH_UNIT
    aunit = Gf.Camera.APERTURE_UNIT
    return {
        'transform': UsdGeom.XformCache(time).GetLocalToWorldTransform(prim),
        'focalLength': gf.focalLength * unit,
        'horizontalAperture': gf.horizontalAperture * aunit,
        'verticalAperture': gf.verticalAperture * aunit,
        'focusDistance': cam.GetFocusDistanceAttr().Get(time),
    }


def light(stage, oid, t):
    prim = stage.GetPrimAtPath(oid)
    if not prim or not prim.HasAPI(UsdLux.LightAPI):
        return None
    time = tc(t)
    api = UsdLux.LightAPI(prim)
    return {
        'transform': UsdGeom.XformCache(time).GetLocalToWorldTransform(prim),
        'intensity': api.GetIntensityAttr().Get(time),
        'color': plain(api.GetColorAttr().Get(time)),
    }


def material_params(stage, oid, t):
    """params:<name> for authored inputs on the material's
    UsdPreviewSurface shader."""
    prim = stage.GetPrimAtPath(oid)
    if not prim or not prim.IsA(UsdShade.Material):
        return None
    out = {}
    for child in Usd.PrimRange(prim):
        shader = UsdShade.Shader(child)
        if not shader or shader.GetIdAttr().Get() != 'UsdPreviewSurface':
            continue
        for inp in shader.GetInputs():
            attr = inp.GetAttr()
            if attr.HasAuthoredValue():
                out['params:' + inp.GetBaseName()] = plain(attr.Get(tc(t)))
    return out
