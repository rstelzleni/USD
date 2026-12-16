#include "pxr/pxr.h"
#include "renderData.h"
#include "valueDescriptor.h"

#include "pxr/base/tf/pyContainerConversions.h"
#include "pxr/base/tf/pyUtils.h"
#include "pxr/base/tf/stringUtils.h"
#include "pxr/base/tf/pyOptional.h"
#include "pxr/base/tf/pyPtrHelpers.h"
#include "pxr/base/tf/pyResultConversions.h"

#include "pxr/usd/usd/pyConversions.h"

#include "pxr/imaging/hdSt/tokens.h"

#include "pxr/external/boost/python.hpp"
#include "pxr/external/boost/python/class.hpp"
#include "pxr/external/boost/python/def.hpp"

#include <optional>

PXR_NAMESPACE_USING_DIRECTIVE

using namespace pxr_boost::python;

// Use an enum to return the MaterialTag values. In C++ these are TfTokens,
// but in HdSt tokens.h they are defined as a limited set of values. We'll
// return these as an enum in python so that it also has this limited set.
//
// Note that I _think_ it is possible for glslfx at least to define new values
// for material tags that are not in the token list. However, these would not
// be used in HdSt to my knowledge, so I'm not supporting them here either. If
// we encounter such a tag (I haven't seen any so far) we'll log a warning and
// return 'other', which is not one of the normal HdSt tags. The other values
// here are taken from Hd tokens.h.
//
// The tags supported by Storm are:
//    defaultMaterialTag : opaque geometry
//    masked : opaque geometry that uses cutout masks (e.g., foliage)
//    displayInOverlay : geometry that should be drawn on top (e.g. guides)
//    translucentToSelection: opaque geometry that allows occluded selection
//                            to show through
//    additive : transparent geometry (cheap OIT solution w/o sorting)
//    translucent: transparent geometry (OIT solution w/ sorted fragment lists)
//    volume : transparent geoometry (raymarched)
//
// Also, these can be blank, so in that case I'm returning defaultMaterialTag.
// I only want to use other to mean, unrecognized tag.

enum class MaterialTag {
    other,
    defaultMaterialTag,
    masked,
    displayInOverlay,
    translucentToSelection,
    additive,
    translucent,
    volume
};

namespace {

    HydraPassthroughValueDescriptor _GetFaceVaryingIndices(
        const HydraPassthroughRenderData::FaceVaryingChannel& self)
    {
        return HydraPassthroughValueDescriptor(self.indices);
    }

    std::vector<std::string> _GetPrimvarNames(
        const HydraPassthroughRenderData::FaceVaryingChannel& self)
    {
        std::vector<std::string> result;
        result.reserve(self.primvars.size());
        for (const auto& primvar : self.primvars) {
            result.push_back(primvar.GetString());
        }
        return result;
    }

    HydraPassthroughValueDescriptor _GetMeshPoints(
        const HydraPassthroughRenderData::MeshData &self)
    {
        return HydraPassthroughValueDescriptor(self.points);
    }

    HydraPassthroughValueDescriptor _GetMeshFaceVertexIndices(
        const HydraPassthroughRenderData::MeshData &self)
    {
        return HydraPassthroughValueDescriptor(VtValue(self.faceVertexIndices));
    }

    HydraPassthroughValueDescriptor _GetMeshPrimitiveParams(
        const HydraPassthroughRenderData::MeshData &self)
    {
        return HydraPassthroughValueDescriptor(self.primitiveParam);
    }

    HydraPassthroughValueDescriptor _GetMeshEdgeIndices(
        const HydraPassthroughRenderData::MeshData &self)
    {
        return HydraPassthroughValueDescriptor(self.edgeIndices);
    }

    HydraPassthroughValueDescriptor _GetMeshInstanceTransforms(
        const HydraPassthroughRenderData::MeshData &self)
    {
        return HydraPassthroughValueDescriptor(VtValue(self.instanceTransforms));
    }

    HydraPassthroughValueDescriptor _GetMeshInstanceIndices(
        const HydraPassthroughRenderData::MeshData &self)
    {
        return HydraPassthroughValueDescriptor(VtValue(self.instanceIndices));
    }

    // Need this to be a function so that it can use TfPySequenceToList
    // return_value_policy.
    const std::vector<GfVec4d> &_GetClippingPlanes(
        const HydraPassthroughRenderData::CameraData &self)
    {
        return self.clipPlanes;
    }

    const std::string _GetLensDistortionType(
        const HydraPassthroughRenderData::CameraData &self)
    {
        return self.lensDistortionType.GetString();
    }

    const std::string _GetLightTextureFormat(
        const HydraPassthroughRenderData::LightData &self)
    {
        return self.textureFormat.GetString();
    }

    const MaterialTag _GetMaterialTag(
        const HydraPassthroughRenderData::MaterialData &self)
    {
        std::unordered_map<TfToken, MaterialTag, TfToken::HashFunctor> tagMap = {
            {TfToken(), MaterialTag::defaultMaterialTag},
            {HdStMaterialTagTokens->defaultMaterialTag, MaterialTag::defaultMaterialTag},
            {HdStMaterialTagTokens->masked, MaterialTag::masked},
            {HdStMaterialTagTokens->displayInOverlay, MaterialTag::displayInOverlay},
            {HdStMaterialTagTokens->translucentToSelection, MaterialTag::translucentToSelection},
            {HdStMaterialTagTokens->additive, MaterialTag::additive},
            {HdStMaterialTagTokens->translucent, MaterialTag::translucent},
            {HdStMaterialTagTokens->volume, MaterialTag::volume},
        };
        auto it = tagMap.find(self.tag);
        if (it != tagMap.end()) {
            return it->second;
        }
        TF_WARN("Material %s has unrecognized material tag '%s'",
                self.id.GetText(), self.tag.GetText());
        return MaterialTag::other;
    }

    const VtDictionary &GetMaterialMetadata(
        const HydraPassthroughRenderData::MaterialData &self)
    {
        return self.materialMetadata;
    }

    const std::vector<HydraPassthroughMaterialParam> &_GetMaterialParams(
        const HydraPassthroughRenderData::MaterialData &self)
    {
        return self.materialParams;
    }

    const std::vector<HydraPassthroughTextureDescriptor> &_GetTextureDescriptors(
        const HydraPassthroughRenderData::MaterialData &self)
    {
        return self.textureDescriptors;
    }

    class Primvar {
    public:
        Primvar(const TfToken &name,
                const HydraPassthroughRenderData::PrimvarData & source) :
            name(name.GetString()),
            interpolation(TfEnum::GetDisplayName(source.interpolation)),
            data(source.data)
        {
        }

        std::string name;
        std::string interpolation;
        HydraPassthroughValueDescriptor data;
    };

    std::vector<Primvar> _GetAllPrimvars(
        const HydraPassthroughRenderData::MeshData &self)
    {
        std::vector<Primvar> result;
        result.reserve(self.primvars.size());
        for (const auto &it : self.primvars) {
            result.emplace_back(it.first, it.second);
        }
        return result;
    }

    std::optional<Primvar> _GetPrimvar(
        const HydraPassthroughRenderData::MeshData &self,
        const TfToken &name)
    {
        auto it = self.primvars.find(name);
        if (it != self.primvars.end()) {
            return Primvar(name, it->second);
        }
        return {};
    }

    std::vector<Primvar> _GetAllInstancePrimvars(
        const HydraPassthroughRenderData::MeshData &self)
    {
        std::vector<Primvar> result;
        result.reserve(self.instancePrimvars.size());
        for (const auto &it : self.instancePrimvars) {
            result.emplace_back(it.first, it.second);
        }
        return result;
    }

    std::optional<Primvar> _GetInstancePrimvar(
        const HydraPassthroughRenderData::MeshData &self,
        const TfToken &name)
    {
        auto it = self.instancePrimvars.find(name);
        if (it != self.instancePrimvars.end()) {
            return Primvar(name, it->second);
        }
        return {};
    }

    const std::vector<HydraPassthroughRenderData::FaceVaryingChannel> &_GetFaceVaryingChannels(
        const HydraPassthroughRenderData::MeshData &self)
    {
        return self.faceVaryingChannels;
    }

    HydraPassthroughValueDescriptor _GetGeomSubsetFaceIndices(
        const HydraPassthroughRenderData::GeomSubsetData &self)
    {
        return HydraPassthroughValueDescriptor(VtValue(self.faceIndices));
    }

    const std::vector<HydraPassthroughRenderData::GeomSubsetData> &_GetGeomSubsets(
        const HydraPassthroughRenderData::MeshData &self)
    {
        return self.geomSubsets;
    }

    const std::vector<HydraPassthroughRenderData::DrawGroup> &_GetDrawGroups(
        const HydraPassthroughRenderData::MeshData &self)
    {
        return self.drawGroups;
    }

    const std::map<int, SdfPath> &_GetInstanceOriginPaths(
        const HydraPassthroughRenderData::SceneGraphInstancerData &self)
    {
        return self.instanceOriginPaths;
    }
}

namespace {

using _AnimRD = HydraPassthroughRenderData;

_AnimRD::AnimationData
_ExtractAnimationCopy(const _AnimRD &self, const std::string &mode)
{
    if (mode != "raw" && mode != "deindexed" && mode != "welded") {
        TfPyThrowValueError(TfStringPrintf(
            "Unsupported animation extraction mode '%s' (expected 'raw', "
            "'deindexed' or 'welded')", mode.c_str()));
    }
    return self.ExtractAnimationCopy(TfToken(mode));
}

std::string
_GetTrackProperty(const _AnimRD::AnimationTrack &t)
{
    return t.property.GetString();
}

std::string
_GetTrackInterpolation(const _AnimRD::AnimationTrack &t)
{
    return t.interpolation.GetString();
}

std::vector<double>
_GetTrackFrames(const _AnimRD::AnimationTrack &t)
{
    return t.frames;
}

std::vector<VtValue>
_GetTrackValues(const _AnimRD::AnimationTrack &t)
{
    return t.GetValues();
}

std::optional<HydraPassthroughValueDescriptor>
_GetTrackValueBuffer(const _AnimRD::AnimationTrack &t)
{
    if (t.buffer.IsEmpty()) {
        return std::nullopt;
    }
    return HydraPassthroughValueDescriptor(t.buffer);
}

size_t
_GetTrackElementsPerFrame(const _AnimRD::AnimationTrack &t)
{
    return t.elementsPerFrame;
}

bool
_GetTrackFrameValuesAreArrays(const _AnimRD::AnimationTrack &t)
{
    return t.frameValuesAreArrays;
}

std::vector<double>
_GetAnimationFrames(const _AnimRD::AnimationData &d)
{
    return d.frames;
}

size_t
_GetTrackCount(const _AnimRD::AnimationData &d)
{
    return d.tracks.size();
}

const _AnimRD::AnimationTrack *
_GetTrack(const _AnimRD::AnimationData &d, size_t index)
{
    if (index >= d.tracks.size()) {
        TfPyThrowIndexError("track index out of range");
    }
    return &d.tracks[index];
}

bool
_RenderDataHasTimeVaryingData(const _AnimRD::RenderData &d)
{
    return d.hasTimeVaryingData;
}

SdfPathVector
_GetTopologyChangedIds(const _AnimRD::AnimationData &d)
{
    return d.topologyChangedIds;
}

} // anonymous namespace

void
wrapRenderData()
{
    using This = HydraPassthroughRenderData;
    scope s = class_<This, TfWeakPtr<This>, noncopyable>("RenderData", no_init)
        .def(TfPyRefAndWeakPtr())
        .def("GetMeshCount", &This::GetMeshCount)
        .def("GetMesh", &This::GetMesh,
             (arg("id")),
             return_internal_reference())
        .def("GetMeshByIndex", &This::GetMeshByIndex,
             (arg("index")),
             return_internal_reference())
        .def("GetCamera", &This::GetCamera,
             (arg("id")),
             return_internal_reference())
        .def("GetCameraCount", &This::GetCameraCount)
        .def("GetCameraByIndex", &This::GetCameraByIndex,
             (arg("index")),
             return_internal_reference())
        .def("GetLight", &This::GetLight,
             (arg("id")),
             return_internal_reference())
        .def("GetLightCount", &This::GetLightCount)
        .def("GetLightByIndex", &This::GetLightByIndex,
             (arg("index")),
             return_internal_reference())
        .def("GetMaterial", &This::GetMaterial,
             (arg("id")),
             return_internal_reference())
        .def("GetMaterialCount", &This::GetMaterialCount)
        .def("GetMaterialByIndex", &This::GetMaterialByIndex,
             (arg("index")),
             return_internal_reference())
        .def("GetSceneGraphInstancer", &This::GetSceneGraphInstancer,
             (arg("id")),
             return_internal_reference())
        .def("GetSceneGraphInstancerCount", &This::GetSceneGraphInstancerCount)
        .def("GetSceneGraphInstancerByIndex", &This::GetSceneGraphInstancerByIndex,
             (arg("index")),
             return_internal_reference())
        .def("GetMeshIds", &This::GetMeshIds,
             return_value_policy<TfPySequenceToList>())
        .def("GetCameraIds", &This::GetCameraIds,
             return_value_policy<TfPySequenceToList>())
        .def("GetLightIds", &This::GetLightIds,
             return_value_policy<TfPySequenceToList>())
        .def("GetMaterialIds", &This::GetMaterialIds,
             return_value_policy<TfPySequenceToList>())
        .def("GetSceneGraphInstancerIds", &This::GetSceneGraphInstancerIds,
             return_value_policy<TfPySequenceToList>())

        .def("ExtractRenderDataCopy", &This::ExtractRenderDataCopy)
        .def("ExtractDeindexedRenderDataCopy",
             &This::ExtractDeindexedRenderDataCopy)
        .def("ExtractWeldedRenderDataCopy",
             &This::ExtractWeldedRenderDataCopy)
        .def("HasTimeVaryingData", &This::HasTimeVaryingData)
        .def("ExtractAnimationCopy", &::_ExtractAnimationCopy,
             (arg("mode")="deindexed"))
        ;

    class_<This::AnimationTrack>("AnimationTrack", no_init)
        .def_readonly("id", &This::AnimationTrack::id)
        .add_property("property", &::_GetTrackProperty)
        .add_property("interpolation", &::_GetTrackInterpolation)
        .def("GetFrames", &::_GetTrackFrames,
             return_value_policy<TfPySequenceToList>())
        .def("GetValues", &::_GetTrackValues,
             return_value_policy<TfPySequenceToList>(),
             "One value per frame, rebuilt from the buffer: copies the "
             "track's data on each call. Prefer GetValueBuffer.")
        .def("GetValueBuffer", &::_GetTrackValueBuffer,
             "All frames' values as one ValueDescriptor, or None (then use "
             "GetValues). Its first dimension is len(GetFrames()) * "
             "GetElementsPerFrame(); the element shape follows.")
        .def("GetElementsPerFrame", &::_GetTrackElementsPerFrame,
             "Elements per frame in GetValueBuffer(); 0 without a buffer.")
        .def("GetFrameValuesAreArrays", &::_GetTrackFrameValuesAreArrays,
             "Whether each frame's value is an array (e.g. points) rather "
             "than one element (e.g. transform).")
        ;

    class_<This::AnimationData>("AnimationData", no_init)
        .def("GetFrames", &::_GetAnimationFrames,
             return_value_policy<TfPySequenceToList>())
        .def("GetTrackCount", &::_GetTrackCount)
        .def("GetTrack", &::_GetTrack, (arg("index")),
             return_internal_reference())
        .def("GetTopologyChangedIds", &::_GetTopologyChangedIds,
             return_value_policy<TfPySequenceToList>())
        ;

    class_<This::RenderData>("RenderDataStruct", no_init)
        .def("HasTimeVaryingData", &::_RenderDataHasTimeVaryingData)
        .def("GetMeshCount", &This::RenderData::GetMeshCount)
        .def("GetMesh", &This::RenderData::GetMesh,
             (arg("id")),
             return_internal_reference())
        .def("GetMeshByIndex", &This::RenderData::GetMeshByIndex,
             (arg("index")),
             return_internal_reference())
        .def("GetCamera", &This::RenderData::GetCamera,
             (arg("id")),
             return_internal_reference())
        .def("GetCameraCount", &This::RenderData::GetCameraCount)
        .def("GetCameraByIndex", &This::RenderData::GetCameraByIndex,
             (arg("index")),
             return_internal_reference())
        .def("GetLight", &This::RenderData::GetLight,
             (arg("id")),
             return_internal_reference())
        .def("GetLightCount", &This::RenderData::GetLightCount)
        .def("GetLightByIndex", &This::RenderData::GetLightByIndex,
             (arg("index")),
             return_internal_reference())
        .def("GetMaterial", &This::RenderData::GetMaterial,
             (arg("id")),
             return_internal_reference())
        .def("GetMaterialCount", &This::RenderData::GetMaterialCount)
        .def("GetMaterialByIndex", &This::RenderData::GetMaterialByIndex,
             (arg("index")),
             return_internal_reference())
        .def("GetSceneGraphInstancer", &This::RenderData::GetSceneGraphInstancer,
             (arg("id")),
             return_internal_reference())
        .def("GetSceneGraphInstancerCount",
             &This::RenderData::GetSceneGraphInstancerCount)
        .def("GetSceneGraphInstancerByIndex",
             &This::RenderData::GetSceneGraphInstancerByIndex,
             (arg("index")),
             return_internal_reference())
        .def("GetMeshIds", &This::RenderData::GetMeshIds,
             return_value_policy<TfPySequenceToList>())
        .def("GetCameraIds", &This::RenderData::GetCameraIds,
             return_value_policy<TfPySequenceToList>())
        .def("GetLightIds", &This::RenderData::GetLightIds,
             return_value_policy<TfPySequenceToList>())
        .def("GetMaterialIds", &This::RenderData::GetMaterialIds,
             return_value_policy<TfPySequenceToList>())
        .def("GetSceneGraphInstancerIds", &This::RenderData::GetSceneGraphInstancerIds,
             return_value_policy<TfPySequenceToList>())
        ;

    class_<This::SceneGraphInstancerData>("SceneGraphInstancerData", no_init)
        .def_readonly("id", &This::SceneGraphInstancerData::id)
        .def("GetInstanceOriginPaths", ::_GetInstanceOriginPaths,
             return_value_policy<TfPyMapToDictionary>())
        ;

    class_<Primvar>("Primvar", no_init)
        .def_readonly("name", &Primvar::name)
        .def_readonly("interpolation", &Primvar::interpolation)
        .def_readonly("data", &Primvar::data)
        ;
    TfPyOptional::python_optional<Primvar>();

    class_<This::FaceVaryingChannel>("FaceVaryingChannel", no_init)
        .def_readonly("channel", &This::FaceVaryingChannel::channel)
        .def("GetIndices", &_GetFaceVaryingIndices)
        .def("GetPrimvarNames", &_GetPrimvarNames)
        ;

    class_<This::GeomSubsetData>("GeomSubsetData", no_init)
        .def_readonly("id", &This::GeomSubsetData::id)
        .def_readonly("materialId", &This::GeomSubsetData::materialId)
        .def("GetFaceIndices", ::_GetGeomSubsetFaceIndices)
        ;

    class_<This::DrawGroup>("DrawGroup", no_init)
        .def_readonly("materialId", &This::DrawGroup::materialId)
        .def_readonly("start", &This::DrawGroup::start)
        .def_readonly("count", &This::DrawGroup::count)
        ;

    class_<This::MeshData>("MeshData", no_init)
        .def_readonly("id", &This::MeshData::id)
        .def_readonly("materialId", &This::MeshData::materialId)
        .def_readonly("visible", &This::MeshData::visible)
        .def_readonly("doubleSided", &This::MeshData::doubleSided)
        .def_readonly("transform", &This::MeshData::transform)
        .def_readonly("faceVaryingChannels", &This::MeshData::faceVaryingChannels)
        .def_readonly("vertexAnimated", &This::MeshData::vertexAnimated)
        .def_readonly("vertexLayoutHash", &This::MeshData::vertexLayoutHash)

        .def("GetAllPrimvars", &_GetAllPrimvars,
             return_value_policy<TfPySequenceToList>())
        .def("GetPrimvar", &_GetPrimvar,(arg("name")))
        .def("GetFaceVaryingChannels", &_GetFaceVaryingChannels,
             return_value_policy<TfPySequenceToList>())
        .def("GetGeomSubsets", &_GetGeomSubsets,
             return_value_policy<TfPySequenceToList>())
        .def("GetDrawGroups", &_GetDrawGroups,
             return_value_policy<TfPySequenceToList>())

        .def("GetPoints", ::_GetMeshPoints)
        .def("GetFaceVertexIndices", ::_GetMeshFaceVertexIndices)
        .def("GetPrimitiveParams", ::_GetMeshPrimitiveParams)
        .def("GetEdgeIndices", ::_GetMeshEdgeIndices)

        .def_readonly("instancerId", &This::MeshData::instancerId)
        .def("GetInstanceTransforms", ::_GetMeshInstanceTransforms)
        .def("GetInstanceIndices", ::_GetMeshInstanceIndices)
        .def("GetAllInstancePrimvars", &_GetAllInstancePrimvars,
             return_value_policy<TfPySequenceToList>())
        .def("GetInstancePrimvar", &_GetInstancePrimvar, (arg("name")))
        ;

    enum_<This::MaterialData::MaterialType>("MaterialType")
        .value("Unknown", This::MaterialData::MaterialType::Unknown)
        .value("PreviewSurface", This::MaterialData::MaterialType::PreviewSurface)
        .value("Volume", This::MaterialData::MaterialType::Volume)
        .value("Other", This::MaterialData::MaterialType::Other)
        ;

    enum_<MaterialTag>("MaterialTag")
        .value("Other", MaterialTag::other)
        .value("Default", MaterialTag::defaultMaterialTag)
        .value("Masked", MaterialTag::masked)
        .value("DisplayInOverlay", MaterialTag::displayInOverlay)
        .value("TranslucentToSelection", MaterialTag::translucentToSelection)
        .value("Additive", MaterialTag::additive)
        .value("Translucent", MaterialTag::translucent)
        .value("Volume", MaterialTag::volume)
        ;

    class_<This::MaterialData>("MaterialData", no_init)
        .def_readonly("id", &This::MaterialData::id)
        .def_readonly("type", &This::MaterialData::type)
        .def("GetMaterialTag", ::_GetMaterialTag)
        .def("GetMaterialMetadata", ::GetMaterialMetadata,
                      return_value_policy<TfPyMapToDictionary>())
        .def("GetMaterialParams", ::_GetMaterialParams,
                      return_value_policy<TfPySequenceToList>())
        .def("GetTextureDescriptors", ::_GetTextureDescriptors,
                      return_value_policy<TfPySequenceToList>())
        ;

    enum_<This::LightData::Type>("LightType")
        .value("Unknown", This::LightData::Type::Unknown)
        .value("Cylinder", This::LightData::Type::Cylinder)
        .value("Disk", This::LightData::Type::Disk)
        .value("Distant", This::LightData::Type::Distant)
        .value("Dome", This::LightData::Type::Dome)
        .value("Rect", This::LightData::Type::Rect)
        .value("Sphere", This::LightData::Type::Sphere)
        ;

    class_<This::LightData>("LightData", no_init)
        .def_readonly("id", &This::LightData::id)
        .def_readonly("type", &This::LightData::type)
        .def_readonly("visible", &This::LightData::visible)
        .def_readonly("transform", &This::LightData::transform)
        .def_readonly("intensity", &This::LightData::intensity)
        .def_readonly("exposure", &This::LightData::exposure)
        .def_readonly("color", &This::LightData::color)
        .def_readonly("enableColorTemperature", &This::LightData::enableColorTemperature)
        .def_readonly("colorTemperature", &This::LightData::colorTemperature)
        .def_readonly("normalize", &This::LightData::normalize)
        .def_readonly("diffuse", &This::LightData::diffuse)
        .def_readonly("specular", &This::LightData::specular)
        .def_readonly("radius", &This::LightData::radius)
        .def_readonly("length", &This::LightData::length)
        .def_readonly("width", &This::LightData::width)
        .def_readonly("height", &This::LightData::height)
        .def_readonly("angle", &This::LightData::angle)
        .def_readonly("treatAsPoint", &This::LightData::treatAsPoint)
        .def_readonly("treatAsLine", &This::LightData::treatAsLine)
        .def_readonly("textureFile", &This::LightData::textureFile)
        .def("GetTextureFormat", ::_GetLightTextureFormat)
        .def_readonly("shapingFocus", &This::LightData::shapingFocus)
        .def_readonly("shapingFocusTint", &This::LightData::shapingFocusTint)
        .def_readonly("shapingConeAngle", &This::LightData::shapingConeAngle)
        .def_readonly("shapingConeSoftness", &This::LightData::shapingConeSoftness)
        .def_readonly("shapingIesFile", &This::LightData::shapingIesFile)
        .def_readonly("shapingIesAngleScale", &This::LightData::shapingIesAngleScale)
        .def_readonly("shapingIesNormalize", &This::LightData::shapingIesNormalize)
        .def_readonly("shadowEnable", &This::LightData::shadowEnable)
        .def_readonly("shadowColor", &This::LightData::shadowColor)
        .def_readonly("shadowDistance", &This::LightData::shadowDistance)
        .def_readonly("shadowFalloff", &This::LightData::shadowFalloff)
        .def_readonly("shadowFalloffGamma", &This::LightData::shadowFalloffGamma)
        ;

    enum_<This::CameraData::Projection>("Projection")
        .value("Perspective", This::CameraData::Projection::Perspective)
        .value("Orthographic", This::CameraData::Projection::Orthographic)
        ;

    enum_<This::CameraData::WindowPolicy>("WindowPolicy")
        .value("MatchVertically", This::CameraData::WindowPolicy::MatchVertically)
        .value("MatchHorizontally", This::CameraData::WindowPolicy::MatchHorizontally)
        .value("Fit", This::CameraData::WindowPolicy::Fit)
        .value("Crop", This::CameraData::WindowPolicy::Crop)
        .value("None", This::CameraData::WindowPolicy::None)
        ;

    class_<This::CameraData>("CameraData", no_init)
        .def_readonly("id", &This::CameraData::id)
        .def_readonly("transform", &This::CameraData::transform)
        .def_readonly("projectionMatrix", &This::CameraData::projectionMatrix)
        .def_readonly("projection", &This::CameraData::projection)
        .def_readonly("horizontalAperture", &This::CameraData::horizontalAperture)
        .def_readonly("verticalAperture", &This::CameraData::verticalAperture)
        .def_readonly("horizontalApertureOffset", &This::CameraData::horizontalApertureOffset)
        .def_readonly("verticalApertureOffset", &This::CameraData::verticalApertureOffset)
        .def_readonly("focalLength", &This::CameraData::focalLength)
        .def_readonly("clippingRange", &This::CameraData::clippingRange)
        .def("GetClipPlanes", ::_GetClippingPlanes,
             return_value_policy<TfPySequenceToList>())
        .def_readonly("fStop", &This::CameraData::fStop)
        .def_readonly("focusDistance", &This::CameraData::focusDistance)
        .def_readonly("focusOn", &This::CameraData::focusOn)
        .def_readonly("dofAspect", &This::CameraData::dofAspect)
        .def_readonly("shutterOpen", &This::CameraData::shutterOpen)
        .def_readonly("shutterClose", &This::CameraData::shutterClose)
        .def_readonly("linearExposureScale", &This::CameraData::linearExposureScale)
        .def("GetLensDistortionType", ::_GetLensDistortionType)
        .def_readonly("lensDistortionK1", &This::CameraData::lensDistortionK1)
        .def_readonly("lensDistortionK2", &This::CameraData::lensDistortionK2)
        .def_readonly("lensDistortionCenter", &This::CameraData::lensDistortionCenter)
        .def_readonly("lensDistortionAnaSq", &This::CameraData::lensDistortionAnaSq)
        .def_readonly("lensDistortionAsym", &This::CameraData::lensDistortionAsym)
        .def_readonly("lensDistortionScale", &This::CameraData::lensDistortionScale)
        .def_readonly("lensDistortionIor", &This::CameraData::lensDistortionIor)
        .def_readonly("splitDiopterCount", &This::CameraData::splitDiopterCount)
        .def_readonly("splitDiopterAngle", &This::CameraData::splitDiopterAngle)
        .def_readonly("splitDiopterOffset1", &This::CameraData::splitDiopterOffset1)
        .def_readonly("splitDiopterWidth1", &This::CameraData::splitDiopterWidth1)
        .def_readonly("splitDiopterFocusDistance1", &This::CameraData::splitDiopterFocusDistance1)
        .def_readonly("splitDiopterOffset2", &This::CameraData::splitDiopterOffset2)
        .def_readonly("splitDiopterWidth2", &This::CameraData::splitDiopterWidth2)
        .def_readonly("splitDiopterFocusDistance2", &This::CameraData::splitDiopterFocusDistance2)
        .def_readonly("windowPolicy", &This::CameraData::windowPolicy)
        ;
}

