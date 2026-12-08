#!/pxrpythonsubst
#
# Rendering repeatedly with one manager: the render data follows the
# current scene. Prims Hydra removes, by a stage edit or by rendering
# another stage, leave it, and re-synced prims replace their data rather
# than adding to it.

from pxr import HydraPassthrough, Sdf, Usd, UsdGeom, UsdLux, UsdShade, Vt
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


if __name__ == '__main__':
    unittest.main()
