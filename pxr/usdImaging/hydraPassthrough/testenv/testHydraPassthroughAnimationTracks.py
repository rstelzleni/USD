#!/pxrpythonsubst
#
# Animation track details the frozen animation harness doesn't cover:
# dedupe of non-finite and quaternion values, the end frame rule, the
# extraction mode check, and the vertex layout hash.

from pxr import Gf, HydraPassthrough, Sdf, Usd, UsdGeom, UsdLux, Vt
import re
import unittest

PREFIX = '/HdPassthroughSceneDelegate'


def _quad(stage, path):
    mesh = UsdGeom.Mesh.Define(stage, path)
    mesh.CreatePointsAttr().Set(Vt.Vec3fArray([
        (0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]))
    mesh.CreateFaceVertexCountsAttr().Set(Vt.IntArray([4]))
    mesh.CreateFaceVertexIndicesAttr().Set(Vt.IntArray([0, 1, 2, 3]))
    return mesh


def _animate(stage, start, end, stride, mode='deindexed'):
    m = HydraPassthrough.RenderManager()
    m.Initialize(HydraPassthrough.RenderSettings())
    try:
        m.RenderAnimation(stage, start, end, stride)
        anim = m.GetRenderData().ExtractAnimationCopy(mode)
        tracks = {}
        for i in range(anim.GetTrackCount()):
            t = anim.GetTrack(i)
            tracks[(str(t.id), t.property)] = (t.GetFrames(), t.GetValues())
        return anim.GetFrames(), tracks
    finally:
        m.Cleanup()


class TestAnimationTracks(unittest.TestCase):
    def test_InfinityIsNotCloseToFinite(self):
        # inf - 1 is inf, and so is the relative tolerance bound, so a naive
        # comparison calls them close and drops the track.
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        light = UsdLux.SphereLight.Define(stage, '/Light')
        light.CreateIntensityAttr().Set(1.0, 1.0)
        light.GetIntensityAttr().Set(float('inf'), 2.0)

        _, tracks = _animate(stage, 1, 2, 1)
        key = (PREFIX + '/Light', 'intensity')
        self.assertIn(key, tracks)
        frames, values = tracks[key]
        self.assertEqual(frames, [1.0, 2.0])
        self.assertEqual(values[1], float('inf'))

    def test_QuaternionNoiseIsDeduped(self):
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        mesh = _quad(stage, '/Quad')
        pv = UsdGeom.PrimvarsAPI(mesh.GetPrim()).CreatePrimvar(
            'orient', Sdf.ValueTypeNames.Quatf, UsdGeom.Tokens.constant)
        pv.Set(Gf.Quatf(1, 0, 0, 0), 1.0)
        pv.Set(Gf.Quatf(1 + 1e-7, 0, 0, 0), 2.0)
        pv.Set(Gf.Quatf(0, 1, 0, 0), 4.0)

        # Rounding noise only: no track.
        _, tracks = _animate(stage, 1, 2, 1)
        self.assertNotIn((PREFIX + '/Quad', 'primvars:orient'), tracks)
        # A real change still makes one.
        _, tracks = _animate(stage, 1, 4, 1)
        self.assertIn((PREFIX + '/Quad', 'primvars:orient'), tracks)

    def test_EndFrame(self):
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        _quad(stage, '/Quad')
        # The stride doesn't land on end: end is added.
        frames, _ = _animate(stage, 1, 3.5, 1)
        self.assertEqual(frames, [1.0, 2.0, 3.0, 3.5])
        # The last sample is within 1e-3 * stride of end: it stands for
        # end, with no near-duplicate frame.
        frames, _ = _animate(stage, 1, 3.0005, 1)
        self.assertEqual(frames, [1.0, 2.0, 3.0])
        frames, _ = _animate(stage, 0, 1.0 + 1e-7, 0.25)
        self.assertEqual(frames, [0.0, 0.25, 0.5, 0.75, 1.0])

    def test_UnsupportedModeRaisesValueError(self):
        stage = Usd.Stage.CreateInMemory()
        _quad(stage, '/Quad')
        m = HydraPassthrough.RenderManager()
        m.Initialize(HydraPassthrough.RenderSettings())
        try:
            m.RenderAnimation(stage, 1, 2, 1)
            with self.assertRaises(ValueError):
                m.GetRenderData().ExtractAnimationCopy('smooth')
        finally:
            m.Cleanup()

    def test_VertexLayoutHash(self):
        stage = Usd.Stage.CreateInMemory()
        _quad(stage, '/Quad')

        def hashes():
            m = HydraPassthrough.RenderManager()
            m.Initialize(HydraPassthrough.RenderSettings())
            try:
                m.Render(stage)
                data = m.GetRenderData()
                path = Sdf.Path(PREFIX + '/Quad')
                return {
                    'raw': data.ExtractRenderDataCopy()
                        .GetMesh(path).vertexLayoutHash,
                    'deindexed': data.ExtractDeindexedRenderDataCopy()
                        .GetMesh(path).vertexLayoutHash,
                    'welded': data.ExtractWeldedRenderDataCopy()
                        .GetMesh(path).vertexLayoutHash,
                }
            finally:
                m.Cleanup()

        first = hashes()
        self.assertEqual(first, hashes())
        for mode, h in first.items():
            self.assertRegex(h, '^%s-[0-9a-f]{16}$' % re.escape(mode))
        self.assertEqual(len(set(first.values())), 3)
        # Pinned: the hash must not change across runs or builds, since
        # caches keep it (ArchHash64 is a fixed algorithm). If this fails
        # after an intended layout change, bump _vertexLayoutFormatVersion
        # and update the value; otherwise the hash itself changed and
        # cached content keyed by it must be flushed.
        self.assertEqual(first['welded'], GOLDEN_WELDED)

    def _tracks(self, stage, start, end, mode='welded'):
        # Welded, the layout the server uses.
        m = HydraPassthrough.RenderManager()
        m.Initialize(HydraPassthrough.RenderSettings())
        try:
            m.RenderAnimation(stage, start, end, 1)
            anim = m.GetRenderData().ExtractAnimationCopy(mode)
            return {(str(t.id), t.property): t for t in
                    (anim.GetTrack(i) for i in range(anim.GetTrackCount()))}
        finally:
            m.Cleanup()

    def _check_buffer(self, track):
        """A buffer holds exactly GetValues(), frame after frame."""
        frames = track.GetFrames()
        values = track.GetValues()
        self.assertEqual(len(values), len(frames))
        buf = track.GetValueBuffer()
        if buf is None:
            self.assertEqual(track.GetElementsPerFrame(), 0)
            return None
        perFrame = track.GetElementsPerFrame()
        self.assertGreater(perFrame, 0)
        self.assertTrue(buf.IsArray())
        self.assertEqual(buf.GetArraySize(), len(frames) * perFrame)
        flat = buf.GetValue()
        # A read-only buffer-protocol view, one row per element, whose
        # element shape is what the ValueDescriptor reports.
        view = memoryview(flat)
        self.assertTrue(view.readonly)
        self.assertEqual(view.shape[0], len(frames) * perFrame)
        itemDims = [d for d in buf.GetArrayItemDimension() if d != 1]
        self.assertEqual(
            [d for d in view.shape[1:]] or [], itemDims or [],
            track.property)
        for f, v in enumerate(values):
            if track.GetFrameValuesAreArrays():
                self.assertEqual(list(flat[f * perFrame:(f + 1) * perFrame]),
                                 list(v))
            else:
                self.assertEqual(perFrame, 1)
                self.assertEqual(flat[f], v)
        return buf

    def test_ValueBuffers(self):
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        xf = UsdGeom.Xform.Define(stage, '/Xf')
        op = xf.AddTranslateOp()
        mesh = _quad(stage, '/Xf/Quad')
        light = UsdLux.SphereLight.Define(stage, '/Light')
        for f in (1.0, 2.0, 3.0):
            op.Set(Gf.Vec3d(f, 0, 0), f)
            mesh.GetPointsAttr().Set(Vt.Vec3fArray([
                (0, 0, f), (1, 0, 0), (1, 1, 0), (0, 1, 0)]), f)
            light.CreateIntensityAttr().Set(f, f)
        mesh.CreateVisibilityAttr().Set(UsdGeom.Tokens.inherited, 1.0)
        mesh.GetVisibilityAttr().Set(UsdGeom.Tokens.invisible, 2.0)
        quatPv = UsdGeom.PrimvarsAPI(mesh.GetPrim()).CreatePrimvar(
            'orient', Sdf.ValueTypeNames.Quatf, UsdGeom.Tokens.constant)
        quatPv.Set(Gf.Quatf(1, 0, 0, 0), 1.0)
        quatPv.Set(Gf.Quatf(0, 1, 0, 0), 3.0)

        tracks = self._tracks(stage, 1, 3)
        # (buffer type, per frame, arrays?)
        expected = {
            (PREFIX + '/Xf/Quad', 'transform'):
                ('VtArray<GfMatrix4d>', 1, False),
            # Vertex-animated: deindexed, 2 triangles x 3 corners.
            (PREFIX + '/Xf/Quad', 'points'): ('VtArray<GfVec3f>', 6, True),
            (PREFIX + '/Xf/Quad', 'visibility'): ('VtArray<bool>', 1, False),
            # Hydra delivers quaternion primvars as vec4s.
            (PREFIX + '/Xf/Quad', 'primvars:orient'):
                ('VtArray<GfVec4f>', 1, False),
            (PREFIX + '/Light', 'intensity'): ('VtArray<float>', 1, False),
        }
        for key, (typeName, perFrame, arrays) in expected.items():
            self.assertIn(key, tracks)
            track = tracks[key]
            buf = self._check_buffer(track)
            self.assertIsNotNone(buf, key)
            self.assertEqual(buf.GetTypeName(), typeName, key)
            self.assertEqual(track.GetElementsPerFrame(), perFrame, key)
            self.assertEqual(track.GetFrameValuesAreArrays(), arrays, key)
        for track in tracks.values():
            self._check_buffer(track)

        # Quaternions are stored (i, j, k, real).
        flat = tracks[(PREFIX + '/Xf/Quad', 'primvars:orient')] \
            .GetValueBuffer().GetValue()
        self.assertEqual(memoryview(flat).tolist()[-1], [1.0, 0.0, 0.0, 0.0])

    def test_ValueBufferShapes(self):
        # A constant track collapses to one sample, and its buffer has one
        # frame. One instance gives one-element arrays per frame, which
        # GetFrameValuesAreArrays tells apart from one value per frame.
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        light = UsdLux.SphereLight.Define(stage, '/Light')
        light.CreateIntensityAttr().Set(1.0, 1.0)
        light.GetIntensityAttr().Set(5.0, 2.0)
        light.GetIntensityAttr().Set(5.0, 3.0)
        instancer = UsdGeom.PointInstancer.Define(stage, '/Instancer')
        _quad(stage, '/Instancer/Proto')
        instancer.CreatePrototypesRel().AddTarget('/Instancer/Proto')
        instancer.CreateProtoIndicesAttr().Set(Vt.IntArray([0]))
        for f in (1.0, 2.0, 3.0):
            instancer.CreatePositionsAttr().Set(
                Vt.Vec3fArray([(f, 0, 0)]), f)

        tracks = self._tracks(stage, 2, 3)
        track = tracks[(PREFIX + '/Light', 'intensity')]
        self.assertEqual(list(track.GetFrames()), [2.0])
        self.assertEqual(track.interpolation, 'step')
        self._check_buffer(track)
        self.assertEqual(track.GetElementsPerFrame(), 1)
        self.assertFalse(track.GetFrameValuesAreArrays())

        matches = [t for k, t in tracks.items()
                   if k[1] == 'instanceTransforms']
        self.assertEqual(len(matches), 1)
        self._check_buffer(matches[0])
        self.assertEqual(matches[0].GetElementsPerFrame(), 1)
        self.assertTrue(matches[0].GetFrameValuesAreArrays())

    def test_ValueBufferEmptyArraysFallBack(self):
        # Every instance goes away for the whole range: the held sample is
        # an empty array, which a buffer couldn't count frames for.
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        instancer = UsdGeom.PointInstancer.Define(stage, '/Instancer')
        _quad(stage, '/Instancer/Proto')
        instancer.CreatePrototypesRel().AddTarget('/Instancer/Proto')
        instancer.CreateProtoIndicesAttr().Set(Vt.IntArray([0, 0]), 1.0)
        instancer.GetProtoIndicesAttr().Set(Vt.IntArray(), 2.0)
        instancer.CreatePositionsAttr().Set(
            Vt.Vec3fArray([(0, 0, 0), (2, 0, 0)]), 1.0)
        instancer.GetPositionsAttr().Set(Vt.Vec3fArray(), 2.0)

        tracks = self._tracks(stage, 2, 3)
        self.assertTrue(tracks)
        for track in tracks.values():
            buf = self._check_buffer(track)
            values = track.GetValues()
            if buf is None and values and hasattr(values[0], '__len__') \
                    and len(values[0]) == 0:
                break
        else:
            self.fail('no track holding empty arrays: %s' % sorted(tracks))

    def test_RangeTrackBuffer(self):
        # A camera's clipping range is a GfRange1f per frame: a buffer of
        # (min, max) rows.
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        camera = UsdGeom.Camera.Define(stage, '/Camera')
        camera.CreateClippingRangeAttr().Set(Gf.Vec2f(1, 100), 1.0)
        camera.GetClippingRangeAttr().Set(Gf.Vec2f(2, 200), 2.0)
        tracks = self._tracks(stage, 1, 2)
        track = tracks[(PREFIX + '/Camera', 'clippingRange')]
        self._check_buffer(track)
        buf = track.GetValueBuffer()
        self.assertEqual(buf.GetTypeName(), 'VtArray<GfRange1f>')
        self.assertEqual(buf.GetArrayItemDimension(), [2])
        self.assertFalse(track.GetFrameValuesAreArrays())
        view = memoryview(buf.GetValue())
        self.assertEqual(view.shape, (2, 2))
        self.assertEqual(view.tolist(), [[1, 100], [2, 200]])

    def test_ValueBufferFallback(self):
        # A point instancer whose instance count changes: the per-frame
        # instanceTransforms lengths differ, so no buffer, and GetValues
        # still gives each frame's value.
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        instancer = UsdGeom.PointInstancer.Define(stage, '/Instancer')
        _quad(stage, '/Instancer/Proto')
        instancer.CreatePrototypesRel().AddTarget('/Instancer/Proto')
        instancer.CreateProtoIndicesAttr().Set(Vt.IntArray([0, 0]), 1.0)
        instancer.GetProtoIndicesAttr().Set(Vt.IntArray([0, 0, 0]), 2.0)
        instancer.CreatePositionsAttr().Set(
            Vt.Vec3fArray([(0, 0, 0), (2, 0, 0)]), 1.0)
        instancer.GetPositionsAttr().Set(
            Vt.Vec3fArray([(0, 0, 0), (2, 0, 0), (4, 0, 0)]), 2.0)

        tracks = self._tracks(stage, 1, 2)
        matches = [k for k in tracks if k[1] == 'instanceTransforms']
        self.assertEqual(len(matches), 1, sorted(tracks))
        track = tracks[matches[0]]
        self.assertIsNone(self._check_buffer(track))
        self.assertEqual([len(v) for v in track.GetValues()], [2, 3])
        for track in tracks.values():
            self._check_buffer(track)


GOLDEN_WELDED = 'welded-59c00f06d16a5f3d'

if __name__ == '__main__':
    unittest.main()
