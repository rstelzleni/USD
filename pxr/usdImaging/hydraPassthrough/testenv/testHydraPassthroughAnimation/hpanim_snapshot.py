#
# FROZEN. Part of the animation test harness; see HARNESS.md.
#
# Turns HydraPassthrough render data (the existing, pre-animation Python
# API) into plain, comparable snapshots keyed by USD paths, and provides
# value comparison and the harness's reference interpolator.

import math
import re

from pxr import Gf, HydraPassthrough, Sdf

SCENE_PREFIX = '/HdPassthroughSceneDelegate'
_FOR_INSTANCER = re.compile(r'/ForInstancer[0-9a-f]+(?=/|$)')
_NI_SPLIT = '/UsdNiPropagatedPrototypes/'
_NI_PROTO = '/UsdNiInstancer/UsdNiPrototype/'

# Mesh primvars that are vertex data for welding/topology purposes.
NORMAL_PRIMVARS = ('normals', 'smoothNormals')

# Properties that are discrete: compared exactly and interpolated as step.
STEP_PROPERTIES = ('visibility', 'instanceIndices', 'projection')

LIGHT_FIELDS = (
    'intensity', 'exposure', 'color', 'enableColorTemperature',
    'colorTemperature', 'normalize', 'diffuse', 'specular', 'radius',
    'length', 'width', 'height', 'angle', 'shapingFocus',
    'shapingFocusTint', 'shapingConeAngle', 'shapingConeSoftness',
    'shadowEnable', 'shadowColor', 'shadowDistance', 'shadowFalloff',
    'shadowFalloffGamma')

CAMERA_FIELDS = (
    'focalLength', 'horizontalAperture', 'verticalAperture',
    'horizontalApertureOffset', 'verticalApertureOffset', 'clippingRange',
    'fStop', 'focusDistance')


# ---------------------------------------------------------------------------
# value conversion

def plain(v):
    """Convert a USD/Vt/Gf value into a comparable plain value.

    Matrices stay Gf.Matrix4d; vectors become tuples of floats; arrays
    become lists of the converted elements."""
    if isinstance(v, HydraPassthrough.ValueDescriptor):
        v = v.GetValue()
    if v is None:
        return None
    if isinstance(v, Gf.Matrix4d):
        return Gf.Matrix4d(v)
    if isinstance(v, Gf.Matrix4f):
        return Gf.Matrix4d(v)
    if isinstance(v, (bool, int, str)):
        return v
    if isinstance(v, float):
        return v
    if isinstance(v, Sdf.Path):
        return str(v)
    name = type(v).__name__
    if name in ('FloatArray', 'DoubleArray', 'IntArray'):
        try:
            return memoryview(v).tolist()
        except (TypeError, ValueError):
            pass
    if name.startswith('Vec') and name[-6:] in ('fArray', 'dArray'):
        # Fast path through the buffer protocol; the same values as the
        # general path (float/double components become Python floats).
        try:
            return [tuple(e) for e in memoryview(v).tolist()]
        except (TypeError, ValueError):
            pass
    if name.endswith('Array') or isinstance(v, list):
        return [plain(e) for e in v]
    if isinstance(v, Gf.Quatf) or isinstance(v, Gf.Quatd) or \
            isinstance(v, Gf.Quath):
        return (float(v.GetReal()),) + tuple(
            float(c) for c in v.GetImaginary())
    if name.startswith('Vec'):
        return tuple(float(c) for c in v)
    if isinstance(v, tuple):
        return tuple(plain(e) for e in v)
    try:
        return float(v)
    except (TypeError, ValueError):
        return str(v)


def _is_matrix(v):
    return isinstance(v, Gf.Matrix4d)


def close(a, b, rtol=1e-5, atol=1e-6, matrix_atol=1e-4):
    """Recursive comparison with the HARNESS.md tolerances."""
    if type(a) is type(b) and type(a) in (list, tuple) and a == b:
        # Fast path: exactly equal sequences are within any tolerance.
        return True
    if _is_matrix(a) or _is_matrix(b):
        if not (_is_matrix(a) and _is_matrix(b)):
            return False
        return all(abs(a[r][c] - b[r][c]) <= max(matrix_atol,
                   rtol * max(abs(a[r][c]), abs(b[r][c])))
                   for r in range(4) for c in range(4))
    if isinstance(a, (list, tuple)) or isinstance(b, (list, tuple)):
        if not (isinstance(a, (list, tuple)) and isinstance(b, (list, tuple))):
            return False
        return len(a) == len(b) and all(
            close(x, y, rtol, atol, matrix_atol) for x, y in zip(a, b))
    if isinstance(a, bool) or isinstance(b, bool):
        return a == b
    if isinstance(a, float) or isinstance(b, float):
        try:
            fa, fb = float(a), float(b)
        except (TypeError, ValueError):
            return False
        if math.isnan(fa) or math.isnan(fb):
            return math.isnan(fa) and math.isnan(fb)
        return abs(fa - fb) <= max(atol, rtol * max(abs(fa), abs(fb)))
    return a == b


def describe_diff(a, b, limit=3):
    """Short human-readable description of where two values differ."""
    if isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            return 'length %d vs %d' % (len(a), len(b))
        bad = [i for i, (x, y) in enumerate(zip(a, b)) if not close(x, y)]
        return '%d/%d elements differ, e.g. [%s]' % (
            len(bad), len(a), '; '.join(
                '%d: %s vs %s' % (i, _short(a[i]), _short(b[i]))
                for i in bad[:limit]))
    return '%s vs %s' % (_short(a), _short(b))


def _short(v):
    if _is_matrix(v):
        return 'M(t=%s)' % (tuple(round(c, 4) for c in v.ExtractTranslation()),)
    s = repr(v)
    return s if len(s) < 120 else s[:117] + '...'


# ---------------------------------------------------------------------------
# object ids

def strip_prefix(hydra_id):
    s = str(hydra_id)
    if s.startswith(SCENE_PREFIX):
        s = s[len(SCENE_PREFIX):]
    return s or '/'


def normalize_path(hydra_or_authored):
    """Remove the scene prefix and generated ForInstancer<hash> parts."""
    return _FOR_INSTANCER.sub('', strip_prefix(hydra_or_authored))


class IdMapper:
    """Maps Hydra ids to the USD-path object ids defined in HARNESS.md.

    Built from one render data's instancer table. Native-instancing origin
    paths are taken from that table."""

    def __init__(self, rd):
        self.origins = {}  # normalized Ni instancer id -> {index: path}
        for k in range(rd.GetSceneGraphInstancerCount()):
            inst = rd.GetSceneGraphInstancerByIndex(k)
            self.origins[str(inst.id)] = {
                int(i): normalize_path(p)
                for i, p in inst.GetInstanceOriginPaths().items()}

    @staticmethod
    def ni_parts(hydra_id):
        """(Ni instancer hydra id, prototype-relative path) or None."""
        s = str(hydra_id)
        if _NI_PROTO not in s:
            return None
        head, rel = s.split(_NI_PROTO, 1)
        return head + '/UsdNiInstancer', rel

    def object_id(self, hydra_id):
        parts = self.ni_parts(hydra_id)
        if parts is None:
            return normalize_path(hydra_id)
        instancer, rel = parts
        origins = self.origins.get(instancer)
        if not origins:
            raise KeyError('no instance origins for %s' % instancer)
        first = origins[min(origins)]
        return first + '/' + rel

    def drawn_instance_keys(self, hydra_id, instance_indices):
        """Keys for drawn instances, or None for multiset comparison."""
        s = str(hydra_id)
        parts = self.ni_parts(hydra_id)
        if parts is None:
            if '/ForInstancer' in s:
                return [('pi', int(i)) for i in instance_indices]
            return None
        if '/ForInstancer' in s.split(_NI_SPLIT, 1)[0]:
            return None  # native nested inside a point instancer
        instancer, rel = parts
        origins = self.origins[instancer]
        return [('ni', origins[int(i)] + '/' + rel) for i in instance_indices]


# ---------------------------------------------------------------------------
# snapshots

class Snapshot:
    """objects: objectId -> {property -> value}
    kinds:   objectId -> 'mesh' | 'camera' | 'light' | 'material'
    meta:    objectId -> {'hydraId', 'topology', 'instanced', ...}"""

    def __init__(self):
        self.objects = {}
        self.kinds = {}
        self.meta = {}
        self.mapper = None

    def copy(self):
        s = Snapshot()
        s.objects = {k: dict(v) for k, v in self.objects.items()}
        s.kinds = dict(self.kinds)
        s.meta = {k: dict(v) for k, v in self.meta.items()}
        s.mapper = self.mapper
        return s

    def _add(self, kind, hydra_id, props, meta=None):
        oid = self.mapper.object_id(hydra_id)
        if oid in self.objects:
            raise ValueError('object id collision: %s (%s and %s)' % (
                oid, self.meta[oid]['hydraId'], hydra_id))
        self.objects[oid] = props
        self.kinds[oid] = kind
        m = {'hydraId': str(hydra_id)}
        m.update(meta or {})
        self.meta[oid] = m
        return oid


def snapshot(rd):
    """Snapshot a RenderDataStruct (an Extract*RenderDataCopy result)."""
    snap = Snapshot()
    snap.mapper = IdMapper(rd)

    for k in range(rd.GetMeshCount()):
        mesh = rd.GetMeshByIndex(k)
        props = {
            'transform': plain(mesh.transform),
            'visibility': bool(mesh.visible),
            'points': plain(mesh.GetPoints()),
        }
        for pv in mesh.GetAllPrimvars():
            if pv.name == 'points':
                continue
            name = 'normals' if pv.name in NORMAL_PRIMVARS else \
                'primvars:' + pv.name
            props[name] = plain(pv.data)
        indices = plain(mesh.GetFaceVertexIndices()) or []
        meta = {
            'topology': (len(props['points'] or []), len(indices)),
            'faceVertexIndices': indices,
            'instanced': not mesh.instancerId.isEmpty,
        }
        if meta['instanced']:
            props['instanceTransforms'] = plain(
                mesh.GetInstanceTransforms()) or []
            props['instanceIndices'] = [
                int(i) for i in (plain(mesh.GetInstanceIndices()) or [])]
        snap._add('mesh', mesh.id, props, meta)

    for k in range(rd.GetCameraCount()):
        cam = rd.GetCameraByIndex(k)
        props = {'transform': plain(cam.transform),
                 'projection': str(cam.projection)}
        for f in CAMERA_FIELDS:
            props[f] = plain(getattr(cam, f))
        snap._add('camera', cam.id, props)

    for k in range(rd.GetLightCount()):
        light = rd.GetLightByIndex(k)
        props = {'transform': plain(light.transform),
                 'visibility': bool(light.visible)}
        for f in LIGHT_FIELDS:
            props[f] = plain(getattr(light, f))
        snap._add('light', light.id, props)

    for k in range(rd.GetMaterialCount()):
        mat = rd.GetMaterialByIndex(k)
        props = {}
        for p in mat.GetMaterialParams():
            props['params:' + p.name] = plain(p.GetFallbackValue())
        snap._add('material', mat.id, props)

    return snap


def drawn_instances(snap, oid):
    """World matrices of the drawn instances of an instanced mesh.

    Returns (keyed dict, None) or (None, multiset list) per HARNESS.md,
    using world_i = transform * instanceTransforms[i]."""
    props = snap.objects[oid]
    xf = props['transform']
    worlds = [xf * m for m in props.get('instanceTransforms') or []]
    keys = snap.mapper.drawn_instance_keys(
        snap.meta[oid]['hydraId'], props.get('instanceIndices') or [])
    if keys is None or len(keys) != len(worlds) or len(set(keys)) != len(keys):
        return None, worlds
    return dict(zip(keys, worlds)), None


# ---------------------------------------------------------------------------
# serialization (baseline files)

def to_json(v):
    if _is_matrix(v):
        return {'m4d': [v[r][c] for r in range(4) for c in range(4)]}
    if isinstance(v, tuple):
        return {'t': list(v)}
    if isinstance(v, list):
        return [to_json(e) for e in v]
    return v


def from_json(v):
    if isinstance(v, dict):
        if 'm4d' in v:
            e = v['m4d']
            return Gf.Matrix4d(*e)
        if 't' in v:
            return tuple(v['t'])
    if isinstance(v, list):
        return [from_json(e) for e in v]
    return v


def snapshot_to_json(snap):
    return {
        oid: {'kind': snap.kinds[oid],
              'props': {p: to_json(v) for p, v in props.items()}}
        for oid, props in sorted(snap.objects.items())}


def json_objects(data):
    return {oid: {p: from_json(v) for p, v in o['props'].items()}
            for oid, o in data.items()}


# ---------------------------------------------------------------------------
# reference interpolation

def _trs(m):
    t = Gf.Transform(m)
    return t.GetTranslation(), t.GetRotation().GetQuat(), t.GetScale()


def _lerp(a, b, u):
    if isinstance(a, (list, tuple)):
        return type(a)(_lerp(x, y, u) for x, y in zip(a, b))
    if isinstance(a, bool) or not isinstance(a, (int, float)):
        return a
    return a + (b - a) * u


def interp_matrix(a, b, u):
    ta, qa, sa = _trs(a)
    tb, qb, sb = _trs(b)
    x = Gf.Transform()
    x.SetScale(sa + (sb - sa) * u)
    x.SetRotation(Gf.Rotation(Gf.Slerp(u, qa, qb)))
    x.SetTranslation(ta + (tb - ta) * u)
    return x.GetMatrix()


def interp_value(a, b, u, mode):
    """Interpolate two sample values; mode is 'step' or 'linear'."""
    if mode == 'step' or u <= 0.0:
        return a
    if u >= 1.0:
        return b
    if _is_matrix(a):
        return interp_matrix(a, b, u)
    if isinstance(a, list) and a and _is_matrix(a[0]):
        if len(a) != len(b):
            return a
        return [interp_matrix(x, y, u) for x, y in zip(a, b)]
    if isinstance(a, list) and isinstance(b, list) and len(a) != len(b):
        return a
    return _lerp(a, b, u)


def evaluate(frames, values, mode, t, eps=1e-9):
    """Evaluate samples at time t. Held before the first and after the
    last sample."""
    if not frames:
        raise ValueError('empty track')
    if t <= frames[0] + eps:
        return values[0]
    if t >= frames[-1] - eps:
        return values[-1]
    for i in range(len(frames) - 1):
        a, b = frames[i], frames[i + 1]
        if abs(t - b) <= eps:
            return values[i + 1]
        if a <= t < b:
            return interp_value(values[i], values[i + 1],
                                (t - a) / (b - a), mode)
    return values[-1]


def ideal_mode(prop, value):
    """The interpolation the harness considers correct for a property."""
    if prop in STEP_PROPERTIES or isinstance(value, bool):
        return 'step'
    if isinstance(value, (str, int)) and not isinstance(value, float):
        return 'step'
    return 'linear'
