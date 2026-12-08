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


GOLDEN_WELDED = 'welded-59c00f06d16a5f3d'

if __name__ == '__main__':
    unittest.main()
