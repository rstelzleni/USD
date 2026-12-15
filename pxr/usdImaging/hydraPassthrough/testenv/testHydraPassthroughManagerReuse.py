#!/pxrpythonsubst
#
# Rendering repeatedly with one manager: the render data follows the
# current scene. Prims Hydra removes, by a stage edit or by rendering
# another stage, leave it, and re-synced prims replace their data rather
# than adding to it.

from pxr import Gf, HydraPassthrough, Sdf, Usd, UsdGeom, UsdLux, UsdShade, Vt
import unittest

PREFIX = '/HdPassthroughSceneDelegate'


def _quad(stage, path):
    mesh = UsdGeom.Mesh.Define(stage, path)
    mesh.CreatePointsAttr().Set(Vt.Vec3fArray([
        (0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]))
    mesh.CreateFaceVertexCountsAttr().Set(Vt.IntArray([4]))
    mesh.CreateFaceVertexIndicesAttr().Set(Vt.IntArray([0, 1, 2, 3]))
    return mesh


def _ids(data):
    return {
        'meshes': {str(p) for p in data.GetMeshIds()},
        'cameras': {str(p) for p in data.GetCameraIds()},
        'lights': {str(p) for p in data.GetLightIds()},
        'instancers': {str(p) for p in data.GetSceneGraphInstancerIds()},
    }


def _native_instances(stage, root):
    proto = UsdGeom.Xform.Define(stage, root + '/Proto')
    _quad(stage, root + '/Proto/Quad')
    proto.GetPrim().SetSpecifier(Sdf.SpecifierClass)
    for name in ('A', 'B'):
        inst = UsdGeom.Xform.Define(stage, root + '/' + name).GetPrim()
        inst.GetInherits().AddInherit(root + '/Proto')
        inst.SetInstanceable(True)


class TestManagerReuse(unittest.TestCase):
    def test_RemovedPrimLeavesRenderData(self):
        stage = Usd.Stage.CreateInMemory()
        _quad(stage, '/Keep')
        _quad(stage, '/Gone')
        UsdGeom.Camera.Define(stage, '/Camera')
        UsdLux.SphereLight.Define(stage, '/Light')

        m = HydraPassthrough.RenderManager()
        m.Initialize(HydraPassthrough.RenderSettings())
        try:
            m.Render(stage)
            ids = _ids(m.GetRenderData())
            self.assertEqual(ids['meshes'], {PREFIX + '/Keep', PREFIX + '/Gone'})
            self.assertEqual(ids['cameras'], {PREFIX + '/Camera'})
            self.assertEqual(ids['lights'], {PREFIX + '/Light'})

            for path in ('/Gone', '/Camera', '/Light'):
                stage.RemovePrim(path)
            m.Render(stage)
            ids = _ids(m.GetRenderData())
            self.assertEqual(ids['meshes'], {PREFIX + '/Keep'})
            self.assertEqual(ids['cameras'], set())
            self.assertEqual(ids['lights'], set())
        finally:
            m.Cleanup()

    def test_AnotherStageReplacesContent(self):
        first = Usd.Stage.CreateInMemory()
        _quad(first, '/First')
        _native_instances(first, '/Instances')
        second = Usd.Stage.CreateInMemory()
        _quad(second, '/Second')

        m = HydraPassthrough.RenderManager()
        m.Initialize(HydraPassthrough.RenderSettings())
        try:
            m.Render(first)
            ids = _ids(m.GetRenderData())
            self.assertIn(PREFIX + '/First', ids['meshes'])
            self.assertTrue(ids['instancers'])

            m.Render(second)
            ids = _ids(m.GetRenderData())
            self.assertEqual(ids['meshes'], {PREFIX + '/Second'})
            self.assertEqual(ids['instancers'], set())
        finally:
            m.Cleanup()

    def test_MaterialResyncReplacesParams(self):
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        mesh = _quad(stage, '/Quad')
        mat = UsdShade.Material.Define(stage, '/Mat')
        shader = UsdShade.Shader.Define(stage, '/Mat/Surface')
        shader.CreateIdAttr('UsdPreviewSurface')
        roughness = shader.CreateInput('roughness', Sdf.ValueTypeNames.Float)
        roughness.Set(0.1, 1.0)
        roughness.Set(0.9, 3.0)
        mat.CreateSurfaceOutput().ConnectToSource(
            shader.ConnectableAPI(), 'surface')
        UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(mat)

        m = HydraPassthrough.RenderManager()
        m.Initialize(HydraPassthrough.RenderSettings())
        try:
            data = m.GetRenderData()

            def params():
                self.assertEqual(data.GetMaterialCount(), 1)
                return data.GetMaterialByIndex(0).GetMaterialParams()

            m.Render(stage)
            count = len(params())
            self.assertGreater(count, 0)
            for time in (2.0, 3.0):
                m.Render(stage, Usd.TimeCode(time))
            self.assertEqual(len(params()), count)
            names = [p.name for p in params()]
            self.assertEqual(len(names), len(set(names)))
        finally:
            m.Cleanup()

    def test_TopologyResyncKeepsTransform(self):
        # A topology re-sync replaces the mesh's entry; the transform, which
        # a topology change doesn't dirty, must survive it, and the resent
        # data must come back whole. The second render re-syncs the topology even
        # at the same time: the first render's time-varying probe leaves
        # the time-varying data dirty.
        stage = Usd.Stage.CreateInMemory()
        stage.SetStartTimeCode(1)
        mesh = _quad(stage, '/Quad')
        mesh.GetFaceVertexCountsAttr().Set(Vt.IntArray([4]), 1.0)
        mesh.GetFaceVertexCountsAttr().Set(Vt.IntArray([3]), 2.0)
        mesh.GetFaceVertexIndicesAttr().Set(Vt.IntArray([0, 1, 2, 3]), 1.0)
        mesh.GetFaceVertexIndicesAttr().Set(Vt.IntArray([0, 1, 2]), 2.0)
        mesh.AddTranslateOp().Set(Gf.Vec3d(5, 6, 7))
        expected = Gf.Matrix4d().SetTranslate(Gf.Vec3d(5, 6, 7))

        m = HydraPassthrough.RenderManager()
        m.Initialize(HydraPassthrough.RenderSettings())
        try:
            data = m.GetRenderData()

            def state():
                mesh = data.GetMesh(PREFIX + '/Quad')
                return (mesh.transform,
                        sorted(p.name for p in mesh.GetAllPrimvars()),
                        list(mesh.GetPoints().GetValue()))

            m.Render(stage)
            first = state()
            self.assertEqual(first[0], expected)
            self.assertIn('points', first[1])
            m.Render(stage)
            self.assertEqual(state(), first)
            m.Render(stage, Usd.TimeCode(2.0))
            self.assertEqual(state()[:2], first[:2])
        finally:
            m.Cleanup()


if __name__ == '__main__':
    unittest.main()
