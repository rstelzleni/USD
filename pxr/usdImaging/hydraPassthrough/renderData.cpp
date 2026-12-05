#include "renderData.h"

#include "pxr/usdImaging/hydraPassthrough/constantVtBufferSource.h"
#include "pxr/usdImaging/hydraPassthrough/fvarTopologyTracker.h"
#include "pxr/usdImaging/hydraPassthrough/hdTypeUtil.h"
#include "pxr/usdImaging/hydraPassthrough/meshPackagingUtil.h"
#include "pxr/usdImaging/hydraPassthrough/subdivision.h"

#include "pxr/base/tf/diagnosticLite.h"
#include "pxr/imaging/hd/camera.h"
#include "pxr/imaging/hd/vtBufferSource.h"
#include "pxr/imaging/hd/primvarsSchema.h"
#include "pxr/imaging/hd/extComputationPrimvarsSchema.h"
#include "pxr/base/tf/hash.h"
#include "pxr/base/tf/stringUtils.h"

#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/gf/matrix4f.h"
#include "pxr/base/gf/vec2d.h"
#include "pxr/base/gf/vec2f.h"
#include "pxr/base/gf/vec3d.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/gf/vec4d.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/base/vt/value.h"
#include "pxr/base/tf/staticTokens.h"

#include <algorithm>
#include <cmath>

#include <numeric>


PXR_NAMESPACE_OPEN_SCOPE

namespace HdTypeUtil = HydraPassthroughHdTypeUtil;
namespace PackagingUtil = HydraPassthroughMeshPackagingUtil;

template <class Map>
static SdfPathVector
_GetIds(const Map& map) {
    SdfPathVector ids;
    ids.reserve(map.size());
    for (const auto& it : map) {
        ids.push_back(it.first);
    }
    return ids;
}

const HydraPassthroughRenderData::MeshData*
HydraPassthroughRenderData::RenderData::GetMesh(const SdfPath& id) const {
    auto it = meshes.find(id);
    if (it != meshes.end()) {
        return &(it->second);
    }
    return nullptr;
}

size_t
HydraPassthroughRenderData::RenderData::GetMeshCount() const {
    return meshes.size();
}

const HydraPassthroughRenderData::MeshData*
HydraPassthroughRenderData::RenderData::GetMeshByIndex(size_t index) const {
    if (index < meshes.size()) {
        auto it = meshes.begin();
        std::advance(it, index);
        return &(it->second);
    }
    TF_RUNTIME_ERROR(
        "Index %zu out of bounds for HydraPassthroughRenderData with %zu meshes.",
        index, meshes.size());
    return nullptr;
}

const HydraPassthroughRenderData::CameraData*
HydraPassthroughRenderData::RenderData::GetCamera(const SdfPath& id) const {
    auto it = cameras.find(id);
    if (it != cameras.end()) {
        return &(it->second);
    }
    return nullptr;
}

size_t
HydraPassthroughRenderData::RenderData::GetCameraCount() const {
    return cameras.size();
}

const HydraPassthroughRenderData::CameraData* 
HydraPassthroughRenderData::RenderData::GetCameraByIndex(size_t index) const {
    if (index >= cameras.size()) {
        TF_RUNTIME_ERROR("Camera index %zu out of range [0,%zu)",
            index, cameras.size());
        return nullptr;
    }

    auto it = cameras.begin();
    std::advance(it, index);
    return &(it->second);
}

const HydraPassthroughRenderData::LightData*
HydraPassthroughRenderData::RenderData::GetLight(const SdfPath& id) const {
    auto it = lights.find(id);
    if (it != lights.end()) {
        return &(it->second);
    }
    return nullptr;
}

size_t
HydraPassthroughRenderData::RenderData::GetLightCount() const {
    return lights.size();
}

const HydraPassthroughRenderData::LightData*
HydraPassthroughRenderData::RenderData::GetLightByIndex(size_t index) const {
    if (index >= lights.size()) {
        TF_RUNTIME_ERROR("Light index %zu out of range [0,%zu)",
            index, lights.size());
        return nullptr;
    }

    auto it = lights.begin();
    std::advance(it, index);
    return &(it->second);
}

const HydraPassthroughRenderData::MaterialData*
HydraPassthroughRenderData::RenderData::GetMaterial(const SdfPath& id) const {
    auto it = materials.find(id);
    if (it != materials.end()) {
        return &(it->second);
    }
    return nullptr;
}

size_t
HydraPassthroughRenderData::RenderData::GetMaterialCount() const {
    return materials.size();
}

const HydraPassthroughRenderData::MaterialData*
HydraPassthroughRenderData::RenderData::GetMaterialByIndex(size_t index) const {
    if (index >= materials.size()) {
        TF_RUNTIME_ERROR("Material index %zu out of range [0,%zu)",
            index, materials.size());
        return nullptr;
    }

    auto it = materials.begin();
    std::advance(it, index);
    return &(it->second);
}

const HydraPassthroughRenderData::SceneGraphInstancerData*
HydraPassthroughRenderData::RenderData::GetSceneGraphInstancer(const SdfPath& id) const {
    auto it = sceneGraphInstancers.find(id);
    if (it != sceneGraphInstancers.end()) {
        return &(it->second);
    }
    return nullptr;
}

size_t
HydraPassthroughRenderData::RenderData::GetSceneGraphInstancerCount() const {
    return sceneGraphInstancers.size();
}

const HydraPassthroughRenderData::SceneGraphInstancerData*
HydraPassthroughRenderData::RenderData::GetSceneGraphInstancerByIndex(size_t index) const {
    if (index >= sceneGraphInstancers.size()) {
        TF_RUNTIME_ERROR("Instancer index %zu out of range [0,%zu)",
            index, sceneGraphInstancers.size());
        return nullptr;
    }

    auto it = sceneGraphInstancers.begin();
    std::advance(it, index);
    return &(it->second);
}

void
HydraPassthroughRenderData::AddMesh(
    const SdfPath& id,
    const MeshData& meshData,
    bool topologyChanged) {
    const std::lock_guard<std::mutex> lock(_meshMutex);
    auto it = _renderData.meshes.find(id);
    if (it == _renderData.meshes.end() || topologyChanged) {
        // New topology: the commit resends indices and primvars, and stale
        // ones (removed primvars, fvar channels) must not survive.
        _renderData.meshes[id] = meshData;
        return;
    }

    // Only replace what sync owns. Transform, points, indices and primvars
    // arrive from the resource registry commit (CopyPrimvarBufferSource),
    // which only resends dirty sources; replacing the whole entry would
    // drop clean ones on a re-sync.
    MeshData &existing = it->second;
    existing.id = meshData.id;
    existing.materialId = meshData.materialId;
    existing.visible = meshData.visible;
    existing.doubleSided = meshData.doubleSided;
    existing.geomSubsets = meshData.geomSubsets;
    existing.instancerId = meshData.instancerId;
    existing.instanceTransforms = meshData.instanceTransforms;
    existing.instanceIndices = meshData.instanceIndices;
    existing.instancePrimvars = meshData.instancePrimvars;
    existing.fvarTopologyTracker = meshData.fvarTopologyTracker;
}

void
HydraPassthroughRenderData::AddCamera(const HdCamera* camera) {
    if (!camera) {
        TF_RUNTIME_ERROR("Null camera pointer in passthrough AddCamera");
        return;
    }

    // XXX RYANS see also HdSceneDelegate::GetCameraParamValue
    CameraData camData;
    camData.id = camera->GetId();
    camData.transform = camera->GetTransform();
    camData.projectionMatrix = camera->ComputeProjectionMatrix();
    camData.projection = camera->GetProjection() == HdCamera::Perspective ?
        CameraData::Projection::Perspective : CameraData::Projection::Orthographic;
    camData.horizontalAperture = camera->GetHorizontalAperture();
    camData.verticalAperture = camera->GetVerticalAperture();
    camData.horizontalApertureOffset = camera->GetHorizontalApertureOffset();
    camData.verticalApertureOffset = camera->GetVerticalApertureOffset();
    camData.focalLength = camera->GetFocalLength();
    camData.clippingRange = camera->GetClippingRange();
    camData.clipPlanes = camera->GetClipPlanes();
    camData.fStop = camera->GetFStop();
    camData.focusDistance = camera->GetFocusDistance();
    camData.focusOn = camera->GetFocusOn();
    camData.dofAspect = camera->GetDofAspect();
    camData.splitDiopterCount = camera->GetSplitDiopterCount();
    camData.splitDiopterAngle = camera->GetSplitDiopterAngle();
    camData.splitDiopterOffset1 = camera->GetSplitDiopterOffset1();
    camData.splitDiopterWidth1 = camera->GetSplitDiopterWidth1();
    camData.splitDiopterFocusDistance1 = camera->GetSplitDiopterFocusDistance1();
    camData.splitDiopterOffset2 = camera->GetSplitDiopterOffset2();
    camData.splitDiopterWidth2 = camera->GetSplitDiopterWidth2();
    camData.splitDiopterFocusDistance2 = camera->GetSplitDiopterFocusDistance2();
    camData.shutterOpen = camera->GetShutterOpen();
    camData.shutterClose = camera->GetShutterClose();
    camData.linearExposureScale = camera->GetLinearExposureScale();
    camData.lensDistortionType = camera->GetLensDistortionType();
    camData.lensDistortionK1 = camera->GetLensDistortionK1();
    camData.lensDistortionK2 = camera->GetLensDistortionK2();
    camData.lensDistortionCenter = camera->GetLensDistortionCenter();
    camData.lensDistortionAnaSq = camera->GetLensDistortionAnaSq();
    camData.lensDistortionAsym = camera->GetLensDistortionAsym();
    camData.lensDistortionScale = camera->GetLensDistortionScale();
    camData.lensDistortionIor = camera->GetLensDistortionIor();

    switch (camera->GetWindowPolicy()) {
        case CameraUtilMatchVertically:
            camData.windowPolicy = CameraData::WindowPolicy::MatchVertically;
            break;
        case CameraUtilMatchHorizontally:
            camData.windowPolicy = CameraData::WindowPolicy::MatchHorizontally;
            break;
        case CameraUtilFit:
            camData.windowPolicy = CameraData::WindowPolicy::Fit;
            break;
        case CameraUtilCrop:
            camData.windowPolicy = CameraData::WindowPolicy::Crop;
            break;
        case CameraUtilDontConform:
            camData.windowPolicy = CameraData::WindowPolicy::None;
            break;
    }

    {
        const std::lock_guard<std::mutex> lock(_recordingMutex);
        if (_recording) {
            _CurrentFrame().cameras[camData.id] = camData;
            return;
        }
    }
    {
        const std::lock_guard<std::mutex> lock(_cameraMutex);
        _renderData.cameras[camData.id] = camData;
    }
}

void
HydraPassthroughRenderData::AddLight(const SdfPath& id,
                                     const LightData& lightData) {
    {
        const std::lock_guard<std::mutex> lock(_recordingMutex);
        if (_recording) {
            _CurrentFrame().lights[id] = lightData;
            return;
        }
    }
    const std::lock_guard<std::mutex> lock(_lightMutex);
    _renderData.lights[id] = lightData;
}

void
HydraPassthroughRenderData::AddMaterial(const SdfPath& id,
                                        const MaterialData& matData) {
    {
        const std::lock_guard<std::mutex> lock(_recordingMutex);
        if (_recording) {
            _CurrentFrame().materials[id] = matData;
            return;
        }
    }
    const std::lock_guard<std::mutex> lock(_materialMutex);
    _renderData.materials[id] = matData;
}

void
HydraPassthroughRenderData::AddSceneGraphInstancer(
                            const SdfPath& id,
                            const SceneGraphInstancerData& instancerData) {
    const std::lock_guard<std::mutex> lock(_instancerMutex);
    _renderData.sceneGraphInstancers[id] = instancerData;
}

static void _UpdateFaceVaryingChannels(HydraPassthroughRenderData::MeshData& meshData,
                                       const TfToken& primvarName) {
    // If this is a face varying primvar, we need to add it to the appropriate
    // channel in faceVaryingChannels

    // Find the channel for this primvar
    int channel = meshData.fvarTopologyTracker->GetChannelFromPrimvar(primvarName);
    if (channel < 0) {
        // Face-varying channels only exist for refined (subdivided) meshes.
        // For unrefined meshes the primvar buffer has already been
        // triangulated into one value per corner of faceVertexIndices, in
        // triangle order, so it needs no channel or index buffer.
        return;
    }

    // Find the channel if it exists, otherwise create a new one
    auto it = std::find_if(meshData.faceVaryingChannels.begin(), meshData.faceVaryingChannels.end(),
        [channel](const HydraPassthroughRenderData::FaceVaryingChannel& c) { return c.channel == channel; });
    if (it == meshData.faceVaryingChannels.end()) {
        // Create new channel
        meshData.faceVaryingChannels.push_back({channel, {}, {primvarName}});
    } else if (std::find(it->primvars.begin(), it->primvars.end(),
                         primvarName) == it->primvars.end()) {
        // Add primvar to existing channel
        it->primvars.push_back(primvarName);
    }
}

static void _UpdateFaceVaryingIndices(int channel, HydraPassthroughRenderData::MeshData& meshData, const VtValue& indices) {
    // This is an index buffer for a face varying primvar channel. We need to
    // add it to the appropriate channel in our output structure
    if (channel < 0) {
        TF_RUNTIME_ERROR("Invalid face varying channel %d for index buffer", channel);
        return;
    }

    // Find the channel if it exists, otherwise create a new one
    auto it = std::find_if(meshData.faceVaryingChannels.begin(), meshData.faceVaryingChannels.end(),
        [channel](const HydraPassthroughRenderData::FaceVaryingChannel& c) { return c.channel == channel; });
    if (it == meshData.faceVaryingChannels.end()) {
        // Create new channel with this index buffer
        meshData.faceVaryingChannels.push_back({channel, indices, {}});
    } else {
        // Add index buffer to existing channel
        it->indices = indices;
    }
}

void
HydraPassthroughRenderData::CopyPrimvarBufferSource(
        const SdfPath& id,
        HdBufferSourceSharedPtr const &source,
        HydraPassthroughResourceRegistry::PrimvarSourceType sourceType,
        HdInterpolation interpolation)
{
    // Early out if this is not a primvar, but ultimately we should handle points and indices
    // also maybe transform and transform inverse? others?
    if (sourceType != HydraPassthroughResourceRegistry::PrimvarSourceType::Primvar &&
        sourceType != HydraPassthroughResourceRegistry::PrimvarSourceType::Index) {
        return;
    }

    if (IsRecording()) {
        // Index buffers only change with topology, which the mesh detects
        // and holds while recording (see HydraPassthroughMesh::Sync).
        if (sourceType ==
                HydraPassthroughResourceRegistry::PrimvarSourceType::Index ||
            source->GetNumElements() == 0) {
            return;
        }
        const TfToken& name = source->GetName();
        if (name == HdTokens->transformInverse) {
            return;
        }
        VtValue value;
        if (auto constantVtSource =
                std::dynamic_pointer_cast<
                HydraPassthroughConstantVtBufferSource>(source)) {
            value = constantVtSource->GetValue();
        } else {
            const bool isArray =
                interpolation != HdInterpolationConstant &&
                interpolation != HdInterpolationCount;
            value = HdTypeUtil::CastRenderDataToCppType(source, isArray);
        }
        _RecordPrimvar(id, name, value, interpolation);
        return;
    }

    const std::lock_guard<std::mutex> lock(_meshMutex);
    auto meshIt = _renderData.meshes.find(id);
    if (meshIt != _renderData.meshes.end()) {

        if (source->GetNumElements() == 0) {
            // Empty buffers, like index buffers for meshes with no indices, don't 
            // need to be processed.
            return;
        }

        const TfToken& name = source->GetName();

        // Check for our special case types that preserve VtValues as is
        if (auto constantVtSource =
                std::dynamic_pointer_cast<
                HydraPassthroughConstantVtBufferSource>(source)) {
            const VtValue& value = constantVtSource->GetValue();
            meshIt->second.primvars[name] = { value, interpolation };
            return;
        }

        // Index buffers and non-constant primvars are always arrays, even
        // when they hold a single element. Only constant primvars (and
        // generic sources, which have no interpolation) can be scalars.
        const bool isArray =
            sourceType == HydraPassthroughResourceRegistry::PrimvarSourceType::Index ||
            (interpolation != HdInterpolationConstant &&
             interpolation != HdInterpolationCount);
        VtValue value(HdTypeUtil::CastRenderDataToCppType(source, isArray));

        // Special case names
        if (name == HdTokens->transform) {
            if (value.IsHolding<GfMatrix4d>()) {
                meshIt->second.transform = value.UncheckedGet<GfMatrix4d>();
            }
            else {
                TF_RUNTIME_ERROR("Expected transform to be of type GfMatrix4d, got %s", value.GetTypeName().c_str());
            }
            return;
        }
        else if (name == HdTokens->transformInverse) {
            if (value.IsHolding<GfMatrix4d>()) {
                meshIt->second.transformInverse = value.UncheckedGet<GfMatrix4d>();
            }
            else {
                TF_RUNTIME_ERROR("Expected transformInverse to be of type GfMatrix4d, got %s", value.GetTypeName().c_str());
            }
            return;
        }
        else if (name == HdTokens->points) {
            // Points is a primvar type, but we want to hold out a separate copy
            meshIt->second.points = value;
        }

        // Handle each source according to its type
        switch (sourceType) {
            case HydraPassthroughResourceRegistry::PrimvarSourceType::Index:
                {
                    // Check if this is an fvar index buffer.
                    //
                    // We don't use the fvar tracker to check this, because it tracks what channel
                    // a primvar is in. For instance, "st" is in channel 0. In this index buffer case
                    // we're getting "here are the indices for a channel" and we'll get a name like
                    // "fvarIndices0" instead of "st". So, ask the subdiv class for the channel number.
                    int channel = HydraPassthroughSubdivision::GetChannelFromPrimvarChannelIndexName(name);
                    if (channel >= 0) {
                        // This is an index buffer for a face varying primvar channel.
                        // We need to add it to the appropriate channel in our output structure
                        _UpdateFaceVaryingIndices(channel, meshIt->second, value);
                    }
                    else {
                        // Not an fvar index, it should be our face indices value
                        if (source->HasChainedBuffer()) {
                            // The chained buffers can contain additional helpful info about the mesh
                            // if it was subdivided
                            HdBufferSpecVector specs;
                            source->GetBufferSpecs(&specs);
                            // We can expect to get 3 of these with some expected names
                            if (specs.size() >= 3 &&
                                specs[0].name == HdTokens->indices&&
                                specs[1].name == HdTokens->primitiveParam &&
                                specs[2].name == HdTokens->edgeIndices) {

                                // The chained buffers will be the second and third items from specs
                                const HdBufferSourceSharedPtrVector &chainedBuffers =
                                    source->GetChainedBuffers();
                                const auto &primitiveParam = chainedBuffers[0];
                                const auto &edgeIndices = chainedBuffers[1];
                                meshIt->second.primitiveParam = HdTypeUtil::CastRenderDataToCppType(primitiveParam, /*forceArray=*/true);
                                meshIt->second.edgeIndices = HdTypeUtil::CastRenderDataToCppType(edgeIndices, /*forceArray=*/true);
                            }
                        }

                        // We can get the indices the same way for subdivs and non-subdivs
                        if (value.IsHolding<VtArray<int>>()) {
                            meshIt->second.faceVertexIndices = value.UncheckedGet<VtArray<int>>();
                        }
                        // An unsubdivided triangle mesh can use GfVec3i for its indices
                        else if (value.IsHolding<VtArray<GfVec3i>>()) {
                            const VtArray<GfVec3i>& vecIndices = value.UncheckedGet<VtArray<GfVec3i>>();
                            VtIntArray intIndices(vecIndices.size() * 3);
                            for (size_t i = 0; i < vecIndices.size(); ++i) {
                                intIndices[i*3] = vecIndices[i][0];
                                intIndices[i*3 + 1] = vecIndices[i][1];
                                intIndices[i*3 + 2] = vecIndices[i][2];
                            }
                            meshIt->second.faceVertexIndices = intIndices;
                        }
                        // An unsubdivided quad mesh would use GfVec4i for indices, but we don't support
                        // returning quads currently.
                        else {
                            TF_WARN("Expected index source to be of type VtArray<int> or VtArray<GfVec3i>, got %s for %s - %s",
                                    value.GetTypeName().c_str(),
                                    id.GetText(), name.GetText());
                        }
                    }
                }
                break;
            case HydraPassthroughResourceRegistry::PrimvarSourceType::Primvar:
                meshIt->second.primvars[name] = { value, interpolation };
                if (interpolation == HdInterpolationFaceVarying) {
                    _UpdateFaceVaryingChannels(meshIt->second, name);
                }
                break;
            case HydraPassthroughResourceRegistry::PrimvarSourceType::Generic:
                meshIt->second.primvars[name] = { value, interpolation };
                break;
        }
    } else {
        TF_RUNTIME_ERROR("Mesh with id %s not found when copying primvar buffer source", id.GetText());
    }
}

namespace {

// Bump when the extracted vertex layout changes in a way the inputs to the
// hash below don't capture.
constexpr int _mappingFormatVersion = 1;

std::string
_ComputeMappingHash(const char *mode,
                    const HydraPassthroughRenderData::MeshData &mesh)
{
    const size_t h = TfHash::Combine(
        std::string(mode),
        mesh.faceVertexIndices,
        mesh.outputCorners,
        mesh.points.GetArraySize(),
        mesh.vertexAnimated,
        _mappingFormatVersion);
    return TfStringPrintf("%s-%016zx", mode, h);
}

bool
_IsVertexAnimated(const HydraPassthroughRenderData::MeshData &mesh,
                  const HdDataSourceLocatorSet &timeVarying)
{
    if (timeVarying.IsEmpty()) {
        return false;
    }
    static const HdDataSourceLocator points =
        HdPrimvarsSchema::GetPointsLocator();
    static const HdDataSourceLocator normals =
        HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->normals);
    if (timeVarying.Intersects(points) || timeVarying.Intersects(normals) ||
        timeVarying.Intersects(
            HdExtComputationPrimvarsSchema::GetDefaultLocator())) {
        return true;
    }
    for (const auto &pv : mesh.primvars) {
        if (pv.second.interpolation == HdInterpolationConstant ||
            pv.second.interpolation == HdInterpolationInstance) {
            continue;
        }
        if (timeVarying.Intersects(
                HdPrimvarsSchema::GetDefaultLocator().Append(pv.first))) {
            return true;
        }
    }
    return false;
}

} // anonymous namespace

HydraPassthroughRenderData::RenderData
HydraPassthroughRenderData::ExtractRenderDataCopy() const {
    RenderData renderData;
    {
        const std::lock_guard<std::mutex> lock1(_meshMutex);
        const std::lock_guard<std::mutex> lock2(_cameraMutex);
        const std::lock_guard<std::mutex> lock3(_lightMutex);
        const std::lock_guard<std::mutex> lock4(_materialMutex);
        const std::lock_guard<std::mutex> lock5(_instancerMutex);
        renderData = _renderData;
    }

    // Geom subsets become per-material draw groups in every extracted
    // copy. This reorders each mesh's primitives so a subset is a
    // contiguous range of the index buffer; the deindexed and welded
    // copies below inherit the groups since both preserve corner order.
    for (auto& meshEntry : renderData.meshes) {
        PackagingUtil::BuildDrawGroups(&meshEntry.second);
    }

    // A primvar on the prototype mesh itself takes precedence over an
    // instance primvar of the same name, matching HdSt (see
    // HdSt_CodeGen::_GenerateInstancePrimvar, which only emits the instance
    // accessor when the rprim doesn't define the primvar). We resolve this
    // here rather than at sync because the mesh's own primvars only arrive
    // when the resource registry commits, after the mesh has synced.
    for (auto& meshEntry : renderData.meshes) {
        MeshData& meshData = meshEntry.second;
        TfTokenVector shadowedNames;
        for (const auto& entry : meshData.instancePrimvars) {
            if (meshData.primvars.count(entry.first) > 0) {
                shadowedNames.push_back(entry.first);
            }
        }
        for (const TfToken& name : shadowedNames) {
            meshData.instancePrimvars.erase(name);
        }
    }

    {
        const std::lock_guard<std::mutex> lock(_timeVaryingMutex);
        for (auto& meshEntry : renderData.meshes) {
            auto it = _timeVaryingLocators.find(meshEntry.first);
            meshEntry.second.vertexAnimated =
                it != _timeVaryingLocators.end() &&
                _IsVertexAnimated(meshEntry.second, it->second);
        }
    }
    for (auto& meshEntry : renderData.meshes) {
        meshEntry.second.mappingHash =
            _ComputeMappingHash("raw", meshEntry.second);
    }
    return renderData;
}

HydraPassthroughRenderData::RenderData
HydraPassthroughRenderData::ExtractDeindexedRenderDataCopy() const {
    RenderData renderData = ExtractRenderDataCopy();
    for (auto& meshEntry : renderData.meshes) {
        PackagingUtil::DeindexMesh(&meshEntry.second);
        meshEntry.second.mappingHash =
            _ComputeMappingHash("deindexed", meshEntry.second);
    }
    return renderData;
}

HydraPassthroughRenderData::RenderData
HydraPassthroughRenderData::ExtractWeldedRenderDataCopy() const {
    RenderData renderData = ExtractRenderDataCopy();
    for (auto& meshEntry : renderData.meshes) {
        MeshData &mesh = meshEntry.second;
        if (mesh.vertexAnimated) {
            // See MeshData::vertexAnimated.
            PackagingUtil::DeindexMesh(&mesh);
        } else {
            PackagingUtil::WeldMesh(&mesh, &mesh.outputCorners);
        }
        mesh.mappingHash = _ComputeMappingHash("welded", mesh);
    }
    return renderData;
}

SdfPathVector
HydraPassthroughRenderData::RenderData::GetMeshIds() const {
    return _GetIds(meshes);
}

SdfPathVector
HydraPassthroughRenderData::RenderData::GetCameraIds() const {
    return _GetIds(cameras);
}

SdfPathVector
HydraPassthroughRenderData::RenderData::GetLightIds() const {
    return _GetIds(lights);
}

SdfPathVector
HydraPassthroughRenderData::RenderData::GetMaterialIds() const {
    return _GetIds(materials);
}

SdfPathVector
HydraPassthroughRenderData::RenderData::GetSceneGraphInstancerIds() const {
    return _GetIds(sceneGraphInstancers);
}

size_t
HydraPassthroughRenderData::GetMeshCount() const
{
    const std::lock_guard<std::mutex> lock(_meshMutex);
    return _renderData.GetMeshCount();
}

const HydraPassthroughRenderData::MeshData*
HydraPassthroughRenderData::GetMesh(const SdfPath& id) const
{
    const std::lock_guard<std::mutex> lock(_meshMutex);
    return _renderData.GetMesh(id);
}

const HydraPassthroughRenderData::MeshData*
HydraPassthroughRenderData::GetMeshByIndex(size_t index) const
{
    const std::lock_guard<std::mutex> lock(_meshMutex);
    return _renderData.GetMeshByIndex(index);
}

const HydraPassthroughRenderData::CameraData*
HydraPassthroughRenderData::GetCamera(const SdfPath& id) const
{
    const std::lock_guard<std::mutex> lock(_cameraMutex);
    return _renderData.GetCamera(id);
}

size_t
HydraPassthroughRenderData::GetCameraCount() const
{
    const std::lock_guard<std::mutex> lock(_cameraMutex);
    return _renderData.GetCameraCount();
}

const HydraPassthroughRenderData::CameraData*
HydraPassthroughRenderData::GetCameraByIndex(size_t index) const
{
    const std::lock_guard<std::mutex> lock(_cameraMutex);
    return _renderData.GetCameraByIndex(index);
}

const HydraPassthroughRenderData::LightData*
HydraPassthroughRenderData::GetLight(const SdfPath& id) const
{
    const std::lock_guard<std::mutex> lock(_lightMutex);
    return _renderData.GetLight(id);
}

size_t
HydraPassthroughRenderData::GetLightCount() const
{
    const std::lock_guard<std::mutex> lock(_lightMutex);
    return _renderData.GetLightCount();
}

const HydraPassthroughRenderData::LightData*
HydraPassthroughRenderData::GetLightByIndex(size_t index) const
{
    const std::lock_guard<std::mutex> lock(_lightMutex);
    return _renderData.GetLightByIndex(index);
}

const HydraPassthroughRenderData::MaterialData*
HydraPassthroughRenderData::GetMaterial(const SdfPath& id) const
{
    const std::lock_guard<std::mutex> lock(_materialMutex);
    return _renderData.GetMaterial(id);
}

size_t
HydraPassthroughRenderData::GetMaterialCount() const
{
    const std::lock_guard<std::mutex> lock(_materialMutex);
    return _renderData.GetMaterialCount();
}

const HydraPassthroughRenderData::MaterialData *
HydraPassthroughRenderData::GetMaterialByIndex(size_t index) const
{
    const std::lock_guard<std::mutex> lock(_materialMutex);
    return _renderData.GetMaterialByIndex(index);
}

const HydraPassthroughRenderData::SceneGraphInstancerData*
HydraPassthroughRenderData::GetSceneGraphInstancer(const SdfPath& id) const
{
    const std::lock_guard<std::mutex> lock(_instancerMutex);
    return _renderData.GetSceneGraphInstancer(id);
}

size_t
HydraPassthroughRenderData::GetSceneGraphInstancerCount() const
{
    const std::lock_guard<std::mutex> lock(_instancerMutex);
    return _renderData.GetSceneGraphInstancerCount();
}

const HydraPassthroughRenderData::SceneGraphInstancerData*
HydraPassthroughRenderData::GetSceneGraphInstancerByIndex(size_t index) const
{
    const std::lock_guard<std::mutex> lock(_instancerMutex);
    return _renderData.GetSceneGraphInstancerByIndex(index);
}

SdfPathVector
HydraPassthroughRenderData::GetMeshIds() const
{
    const std::lock_guard<std::mutex> lock(_meshMutex);
    return _renderData.GetMeshIds();
}

SdfPathVector
HydraPassthroughRenderData::GetCameraIds() const
{
    const std::lock_guard<std::mutex> lock(_cameraMutex);
    return _renderData.GetCameraIds();
}

SdfPathVector
HydraPassthroughRenderData::GetLightIds() const
{
    const std::lock_guard<std::mutex> lock(_lightMutex);
    return _renderData.GetLightIds();
}

SdfPathVector
HydraPassthroughRenderData::GetMaterialIds() const
{
    const std::lock_guard<std::mutex> lock(_materialMutex);
    return _renderData.GetMaterialIds();
}

SdfPathVector
HydraPassthroughRenderData::GetSceneGraphInstancerIds() const
{
    const std::lock_guard<std::mutex> lock(_instancerMutex);
    return _renderData.GetSceneGraphInstancerIds();
}


// ---------------------------------------------------------------------------
// Animation recording

TF_DEFINE_PRIVATE_TOKENS(
    _animTokens,
    (transform)
    (visibility)
    (instance)
    (instanceTransforms)
    (instanceIndices)
    (points)
    (normals)
    (smoothNormals)
    (step)
    (linear)
    (raw)
    (deindexed)
);

void
HydraPassthroughRenderData::BeginRecording()
{
    const std::lock_guard<std::mutex> lock(_recordingMutex);
    _recording = true;
    _frames.clear();
    _topologyChanged.clear();
}

void
HydraPassthroughRenderData::BeginFrame(double time)
{
    const std::lock_guard<std::mutex> lock(_recordingMutex);
    if (!_recording) {
        TF_CODING_ERROR("BeginFrame called while not recording");
        return;
    }
    _frames.emplace_back();
    _frames.back().time = time;
}

void
HydraPassthroughRenderData::EndRecording()
{
    const std::lock_guard<std::mutex> lock(_recordingMutex);
    _recording = false;
}

bool
HydraPassthroughRenderData::IsRecording() const
{
    const std::lock_guard<std::mutex> lock(_recordingMutex);
    return _recording;
}

HydraPassthroughRenderData::_FrameSamples &
HydraPassthroughRenderData::_CurrentFrame()
{
    if (_frames.empty()) {
        // Syncs before the first BeginFrame; keep them somewhere harmless.
        TF_CODING_ERROR("Recording a sample before BeginFrame");
        _frames.emplace_back();
    }
    return _frames.back();
}

void
HydraPassthroughRenderData::AddMeshSample(
    const SdfPath& id,
    const MeshData& meshData,
    const TfTokenVector& fields)
{
    if (fields.empty()) {
        return;
    }
    const std::lock_guard<std::mutex> lock(_recordingMutex);
    _MeshSample &sample = _CurrentFrame().meshes[id];
    for (const TfToken &field : fields) {
        sample.fields.insert(field);
        if (field == _animTokens->visibility) {
            sample.data.visible = meshData.visible;
        } else if (field == _animTokens->instance) {
            sample.data.instanceTransforms = meshData.instanceTransforms;
            sample.data.instanceIndices = meshData.instanceIndices;
            sample.data.instancePrimvars = meshData.instancePrimvars;
        }
    }
}

void
HydraPassthroughRenderData::_RecordPrimvar(
    const SdfPath& id,
    const TfToken& name,
    const VtValue& value,
    HdInterpolation interpolation)
{
    const std::lock_guard<std::mutex> lock(_recordingMutex);
    _MeshSample &sample = _CurrentFrame().meshes[id];
    if (name == HdTokens->transform) {
        if (value.IsHolding<GfMatrix4d>()) {
            sample.data.transform = value.UncheckedGet<GfMatrix4d>();
            sample.fields.insert(_animTokens->transform);
        }
        return;
    }
    if (name == HdTokens->points) {
        sample.data.points = value;
    }
    sample.data.primvars[name] = { value, interpolation };
    sample.fields.insert(name);
}

bool
HydraPassthroughRenderData::MarkTopologyChanged(const SdfPath& id)
{
    {
        const std::lock_guard<std::mutex> lock(_meshMutex);
        if (_renderData.meshes.find(id) == _renderData.meshes.end()) {
            return false;
        }
    }
    const std::lock_guard<std::mutex> lock(_recordingMutex);
    return _topologyChanged.insert(id).second;
}

void
HydraPassthroughRenderData::SetTimeVaryingLocators(
    std::map<SdfPath, HdDataSourceLocatorSet> &&locators)
{
    const std::lock_guard<std::mutex> lock(_timeVaryingMutex);
    _timeVaryingLocators = std::move(locators);
}

SdfPathVector
HydraPassthroughRenderData::GetTopologyChangedIds() const
{
    const std::lock_guard<std::mutex> lock(_recordingMutex);
    return SdfPathVector(_topologyChanged.begin(), _topologyChanged.end());
}

namespace {

using _RD = HydraPassthroughRenderData;

bool
_IsVertexField(const TfToken &field)
{
    return field != _animTokens->transform &&
           field != _animTokens->visibility &&
           field != _animTokens->instance;
}

TfToken
_PropertyForField(const TfToken &field)
{
    if (field == _animTokens->normals || field == _animTokens->smoothNormals) {
        return _animTokens->normals;
    }
    if (field == _animTokens->points || field == _animTokens->transform ||
        field == _animTokens->visibility) {
        return field;
    }
    return TfToken("primvars:" + field.GetString());
}

TfToken
_InterpolationFor(const TfToken &property, const VtValue &value)
{
    if (property == _animTokens->visibility ||
        property == _animTokens->instanceIndices ||
        value.IsHolding<bool>() || value.IsHolding<int>() ||
        value.IsHolding<TfToken>() || value.IsHolding<std::string>() ||
        value.IsHolding<SdfPath>() ||
        value.IsHolding<VtBoolArray>() || value.IsHolding<VtIntArray>() ||
        value.IsHolding<VtTokenArray>() || value.IsHolding<VtStringArray>()) {
        return _animTokens->step;
    }
    return _animTokens->linear;
}

// Per-field accessors for sprims, named as the track properties.
template <class T>
using _FieldTable = std::vector<std::pair<TfToken, VtValue (*)(const T &)>>;

#define _FIELD(T, name) \
    { TfToken(#name), [](const T &d) { return VtValue(d.name); } }

const _FieldTable<_RD::CameraData> &
_CameraFields()
{
    using C = _RD::CameraData;
    static const _FieldTable<C> table = {
        _FIELD(C, transform),
        _FIELD(C, focalLength),
        _FIELD(C, horizontalAperture),
        _FIELD(C, verticalAperture),
        _FIELD(C, horizontalApertureOffset),
        _FIELD(C, verticalApertureOffset),
        _FIELD(C, clippingRange),
        _FIELD(C, fStop),
        _FIELD(C, focusDistance),
        _FIELD(C, focusOn),
        _FIELD(C, dofAspect),
        _FIELD(C, shutterOpen),
        _FIELD(C, shutterClose),
        _FIELD(C, linearExposureScale),
    };
    return table;
}

const _FieldTable<_RD::LightData> &
_LightFields()
{
    using L = _RD::LightData;
    static const _FieldTable<L> table = {
        _FIELD(L, transform),
        { TfToken("visibility"),
          [](const L &d) { return VtValue(d.visible); } },
        _FIELD(L, intensity),
        _FIELD(L, exposure),
        _FIELD(L, color),
        _FIELD(L, enableColorTemperature),
        _FIELD(L, colorTemperature),
        _FIELD(L, normalize),
        _FIELD(L, diffuse),
        _FIELD(L, specular),
        _FIELD(L, radius),
        _FIELD(L, length),
        _FIELD(L, width),
        _FIELD(L, height),
        _FIELD(L, angle),
        _FIELD(L, shapingFocus),
        _FIELD(L, shapingFocusTint),
        _FIELD(L, shapingConeAngle),
        _FIELD(L, shapingConeSoftness),
        _FIELD(L, shadowEnable),
        _FIELD(L, shadowColor),
        _FIELD(L, shadowDistance),
        _FIELD(L, shadowFalloff),
        _FIELD(L, shadowFalloffGamma),
    };
    return table;
}

#undef _FIELD

// Dedupe equality. Floating-point data compares within a relative 1e-5 /
// absolute 1e-6 tolerance: re-evaluating unchanged data at another time
// (skinning, transform composition) differs from the base by a few ulps,
// and a track of rounding noise is not animation. Everything else, and
// any NaN, compares exactly.
constexpr double _dedupeRtol = 1e-5;
constexpr double _dedupeAtol = 1e-6;

template <class S>
bool
_CloseComponents(const S *a, const S *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        const double x = a[i], y = b[i];
        if (x == y) continue;
        if (!(std::abs(x - y) <=
              std::max(_dedupeAtol,
                       _dedupeRtol * std::max(std::abs(x), std::abs(y))))) {
            return false;
        }
    }
    return true;
}

template <class T> struct _Components;
#define _SCALAR_COMPONENTS(T)                                              \
    template <> struct _Components<T> {                                    \
        static const T *Data(const T &v) { return &v; }                    \
        static constexpr size_t size = 1;                                  \
    };
#define _GF_COMPONENTS(T, N)                                               \
    template <> struct _Components<T> {                                    \
        static const auto *Data(const T &v) { return v.data(); }           \
        static constexpr size_t size = N;                                  \
    };
_SCALAR_COMPONENTS(float)
_SCALAR_COMPONENTS(double)
_GF_COMPONENTS(GfVec2f, 2) _GF_COMPONENTS(GfVec3f, 3) _GF_COMPONENTS(GfVec4f, 4)
_GF_COMPONENTS(GfVec2d, 2) _GF_COMPONENTS(GfVec3d, 3) _GF_COMPONENTS(GfVec4d, 4)
_GF_COMPONENTS(GfMatrix4f, 16) _GF_COMPONENTS(GfMatrix4d, 16)
#undef _SCALAR_COMPONENTS
#undef _GF_COMPONENTS

template <class T>
bool
_CloseAs(const VtValue &a, const VtValue &b, bool *handled)
{
    using C = _Components<T>;
    if (a.IsHolding<T>() && b.IsHolding<T>()) {
        *handled = true;
        return _CloseComponents(C::Data(a.UncheckedGet<T>()),
                                C::Data(b.UncheckedGet<T>()), C::size);
    }
    if (a.IsHolding<VtArray<T>>() && b.IsHolding<VtArray<T>>()) {
        *handled = true;
        const VtArray<T> &x = a.UncheckedGet<VtArray<T>>();
        const VtArray<T> &y = b.UncheckedGet<VtArray<T>>();
        if (x.size() != y.size()) return false;
        for (size_t i = 0; i < x.size(); ++i) {
            if (!_CloseComponents(C::Data(x[i]), C::Data(y[i]), C::size)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

bool
_DedupeEqual(const VtValue &a, const VtValue &b)
{
    if (a == b) return true;
    bool handled = false;
    bool close = false;
    // Stops at the first type that matches.
    (void)((close = _CloseAs<float>(a, b, &handled), handled) ||
           (close = _CloseAs<double>(a, b, &handled), handled) ||
           (close = _CloseAs<GfVec2f>(a, b, &handled), handled) ||
           (close = _CloseAs<GfVec3f>(a, b, &handled), handled) ||
           (close = _CloseAs<GfVec4f>(a, b, &handled), handled) ||
           (close = _CloseAs<GfVec2d>(a, b, &handled), handled) ||
           (close = _CloseAs<GfVec3d>(a, b, &handled), handled) ||
           (close = _CloseAs<GfVec4d>(a, b, &handled), handled) ||
           (close = _CloseAs<GfMatrix4f>(a, b, &handled), handled) ||
           (close = _CloseAs<GfMatrix4d>(a, b, &handled), handled));
    return handled && close;
}

// Accumulates one track per property for one object, then applies the
// dedupe rule against the base values (see AnimationTrack).
class _TrackBuilder {
public:
    _TrackBuilder(const SdfPath &id, const std::vector<double> &frames)
        : _id(id), _frames(frames) {}

    void SetBase(const TfToken &property, const VtValue &v) {
        _base[property] = v;
    }

    void Add(size_t frameIndex, const TfToken &property, const VtValue &v) {
        auto &values = _values[property];
        values.resize(_frames.size());
        values[frameIndex] = v;
    }

    void Emit(std::vector<_RD::AnimationTrack> *out) {
        for (auto &entry : _values) {
            std::vector<VtValue> &values = entry.second;
            auto baseIt = _base.find(entry.first);
            if (baseIt != _base.end() &&
                std::all_of(values.begin(), values.end(),
                            [&](const VtValue &v) {
                                return _DedupeEqual(v, baseIt->second);
                            })) {
                // Nothing to tell the client.
                continue;
            }
            // Collapse to one held sample only when that sample differs
            // from the base: a held value within tolerance of the base
            // would read as "unchanged" while other frames are not.
            const bool constant =
                (baseIt == _base.end() ||
                 !_DedupeEqual(values.front(), baseIt->second)) &&
                std::all_of(values.begin(), values.end(),
                            [&](const VtValue &v) {
                                return _DedupeEqual(v, values.front());
                            });

            _RD::AnimationTrack track;
            track.id = _id;
            track.property = entry.first;
            if (constant) {
                // Constant within the range but not the base value: one
                // held sample, so the client doesn't keep showing the base.
                track.frames = {_frames.front()};
                track.values = {values.front()};
                track.interpolation = _animTokens->step;
            } else {
                track.frames = _frames;
                track.values = std::move(values);
                VtValue first;
                for (const VtValue &v : track.values) {
                    if (!v.IsEmpty()) {
                        first = v;
                        break;
                    }
                }
                track.interpolation =
                    _InterpolationFor(track.property, first);
            }
            out->push_back(std::move(track));
        }
    }

private:
    SdfPath _id;
    const std::vector<double> &_frames;
    std::map<TfToken, std::vector<VtValue>> _values;
    std::map<TfToken, VtValue> _base;
};

// Brings a raw mesh into an extraction mode's layout, reusing the base
// mesh's mapping for the welded layout: `corners` holds each welded
// vertex's representative corner, `cornerToVertex` each corner's welded
// vertex. Returns false when the frame's values differ between corners
// that the base welded together: the mesh's vertex data changed in a way
// the time-varying probe did not predict, so the welded layout can't
// represent it exactly.
bool
_ExpandMesh(_RD::MeshData *mesh, bool deindex, const VtIntArray &corners,
            const VtIntArray &cornerToVertex)
{
    PackagingUtil::BuildDrawGroups(mesh);
    if (!deindex) {
        return true;
    }
    PackagingUtil::DeindexMesh(mesh);
    if (corners.empty()) {
        return true;
    }
    const size_t numCorners = mesh->faceVertexIndices.size();
    const bool canVerify = cornerToVertex.size() == numCorners;
    bool consistent = true;
    auto weld = [&](VtValue *value) {
        VtValue welded = PackagingUtil::GatherElements(*value, corners);
        if (canVerify && consistent &&
            PackagingUtil::GatherElements(welded, cornerToVertex) != *value) {
            consistent = false;
        }
        *value = std::move(welded);
    };
    if (mesh->points.GetArraySize() == numCorners) {
        weld(&mesh->points);
    }
    for (auto &pv : mesh->primvars) {
        // Same columns WeldMesh remaps: per-corner data, not constant or
        // per-instance.
        if (pv.second.interpolation != HdInterpolationConstant &&
            pv.second.interpolation != HdInterpolationInstance &&
            pv.second.data.GetArraySize() == numCorners) {
            weld(&pv.second.data);
        }
    }
    return consistent;
}

} // anonymous namespace

HydraPassthroughRenderData::AnimationData
HydraPassthroughRenderData::ExtractAnimationCopy(const TfToken& mode) const
{
    AnimationData out;
    static const TfToken welded("welded");
    if (mode != _animTokens->raw && mode != _animTokens->deindexed &&
        mode != welded) {
        TF_CODING_ERROR("Unsupported animation extraction mode '%s'",
                        mode.GetText());
        return out;
    }

    // Snapshot the recorded samples, and the base data they apply to in
    // the requested layout (welded base meshes provide their mapping).
    std::vector<_FrameSamples> frames;
    std::set<SdfPath> topologyChanged;
    {
        const std::lock_guard<std::mutex> lock(_recordingMutex);
        frames = _frames;
        topologyChanged = _topologyChanged;
    }
    // Raw base for overlaying samples, extracted base for the layout.
    const RenderData base = ExtractRenderDataCopy();
    const RenderData layout =
        mode == welded ? ExtractWeldedRenderDataCopy() : base;
    const bool deindex = mode != _animTokens->raw;

    for (const _FrameSamples &frame : frames) {
        out.frames.push_back(frame.time);
    }
    out.topologyChangedIds.assign(topologyChanged.begin(),
                                  topologyChanged.end());
    if (frames.empty()) {
        return out;
    }

    // Objects in sorted order so output order doesn't depend on hash maps.
    std::set<SdfPath> meshIds, cameraIds, lightIds, materialIds;
    for (const _FrameSamples &frame : frames) {
        for (const auto &e : frame.meshes) meshIds.insert(e.first);
        for (const auto &e : frame.cameras) cameraIds.insert(e.first);
        for (const auto &e : frame.lights) lightIds.insert(e.first);
        for (const auto &e : frame.materials) materialIds.insert(e.first);
    }

    // Meshes. A prim that isn't dirty at a frame holds its value from the
    // previous frame (or the base, before its first sample): that is what
    // Hydra's dirty tracking guarantees, so carrying values forward is
    // exact, not an approximation.
    for (const SdfPath &id : meshIds) {
        auto baseIt = base.meshes.find(id);
        if (baseIt == base.meshes.end()) {
            continue;
        }
        // The base copy went through BuildDrawGroups; overlay onto the
        // raw entry so the expansion below runs exactly once.
        MeshData raw;
        {
            const std::lock_guard<std::mutex> lock(_meshMutex);
            auto rawIt = _renderData.meshes.find(id);
            if (rawIt == _renderData.meshes.end()) continue;
            raw = rawIt->second;
        }
        VtIntArray corners, cornerToVertex;
        if (mode == welded) {
            auto layoutIt = layout.meshes.find(id);
            if (layoutIt != layout.meshes.end()) {
                corners = layoutIt->second.outputCorners;
                cornerToVertex = layoutIt->second.faceVertexIndices;
            }
        }
        bool weldConsistent = true;
        const bool holdVertexData = topologyChanged.count(id) > 0;

        std::set<TfToken> fields;
        for (const _FrameSamples &frame : frames) {
            auto it = frame.meshes.find(id);
            if (it == frame.meshes.end()) continue;
            for (const TfToken &f : it->second.fields) {
                if (holdVertexData && _IsVertexField(f)) continue;
                fields.insert(f);
            }
        }
        // A refined mesh can carry both authored normals and computed
        // smoothNormals. Both map to the "normals" property; authored
        // normals win, as in the base render the client draws with them.
        if (fields.count(_animTokens->normals) ||
            raw.primvars.count(_animTokens->normals)) {
            fields.erase(_animTokens->smoothNormals);
        }
        if (fields.empty()) {
            continue;
        }
        const bool anyVertexField = std::any_of(
            fields.begin(), fields.end(), _IsVertexField);

        _TrackBuilder builder(id, out.frames);
        MeshData state = raw;
        MeshData expanded;

        auto addOutputs = [&](const MeshData &st, const MeshData &ex,
                              auto &&add) {
            for (const TfToken &f : fields) {
                if (f == _animTokens->transform) {
                    add(f, VtValue(st.transform));
                } else if (f == _animTokens->visibility) {
                    add(f, VtValue(st.visible));
                } else if (f == _animTokens->instance) {
                    add(_animTokens->instanceTransforms,
                        VtValue(st.instanceTransforms));
                    add(_animTokens->instanceIndices,
                        VtValue(st.instanceIndices));
                    // Per-instance primvars, minus those shadowed by the
                    // mesh's own primvars (see ExtractRenderDataCopy).
                    for (const auto &pv : st.instancePrimvars) {
                        if (st.primvars.count(pv.first)) continue;
                        add(TfToken("instancePrimvars:" +
                                    pv.first.GetString()),
                            pv.second.data);
                    }
                } else if (f == _animTokens->points) {
                    add(f, ex.points);
                } else {
                    auto pv = ex.primvars.find(f);
                    add(_PropertyForField(f),
                        pv != ex.primvars.end() ? pv->second.data : VtValue());
                }
            }
        };

        // Base values, for the dedupe rule.
        if (anyVertexField) {
            expanded = state;
            _ExpandMesh(&expanded, deindex, corners, cornerToVertex);
        }
        addOutputs(state, expanded, [&](const TfToken &p, const VtValue &v) {
            builder.SetBase(p, v);
        });

        for (size_t k = 0; k < frames.size(); ++k) {
            bool vertexChanged = false;
            auto it = frames[k].meshes.find(id);
            if (it != frames[k].meshes.end()) {
                const MeshData &d = it->second.data;
                for (const TfToken &f : it->second.fields) {
                    if (!fields.count(f)) continue;
                    if (f == _animTokens->transform) {
                        state.transform = d.transform;
                    } else if (f == _animTokens->visibility) {
                        state.visible = d.visible;
                    } else if (f == _animTokens->instance) {
                        state.instanceTransforms = d.instanceTransforms;
                        state.instanceIndices = d.instanceIndices;
                        state.instancePrimvars = d.instancePrimvars;
                    } else {
                        if (f == _animTokens->points) {
                            state.points = d.points;
                        }
                        auto pv = d.primvars.find(f);
                        if (pv != d.primvars.end()) {
                            state.primvars[f] = pv->second;
                        }
                        vertexChanged = true;
                    }
                }
            }
            // Vertex data goes through the base's extraction (and mapping),
            // so tracks match its layout.
            if (vertexChanged) {
                expanded = state;
                weldConsistent &=
                    _ExpandMesh(&expanded, deindex, corners, cornerToVertex);
            }
            addOutputs(state, expanded,
                       [&](const TfToken &p, const VtValue &v) {
                           builder.Add(k, p, v);
                       });
        }
        if (!weldConsistent) {
            TF_WARN("HydraPassthrough: the vertex data of %s changes over "
                    "time in a way the welded layout can't represent (it "
                    "was not detected as time-varying before welding). "
                    "Its welded animation tracks are approximate; use the "
                    "deindexed mode for exact values.", id.GetText());
        }
        builder.Emit(&out.tracks);
    }

    // Cameras and lights: one track per field.
    auto pivotSprims = [&](const std::set<SdfPath> &ids, auto baseMap,
                           auto framesMember, const auto &table) {
        for (const SdfPath &id : ids) {
            auto baseIt = baseMap->find(id);
            if (baseIt == baseMap->end()) continue;
            auto state = baseIt->second;
            _TrackBuilder builder(id, out.frames);
            for (const auto &field : table) {
                builder.SetBase(field.first, field.second(state));
            }
            for (size_t k = 0; k < frames.size(); ++k) {
                const auto &samples = frames[k].*framesMember;
                auto it = samples.find(id);
                if (it != samples.end()) {
                    state = it->second;
                }
                for (const auto &field : table) {
                    builder.Add(k, field.first, field.second(state));
                }
            }
            builder.Emit(&out.tracks);
        }
    };
    pivotSprims(cameraIds, &base.cameras, &_FrameSamples::cameras,
                _CameraFields());
    pivotSprims(lightIds, &base.lights, &_FrameSamples::lights,
                _LightFields());

    // Materials: one track per parameter.
    for (const SdfPath &id : materialIds) {
        auto baseIt = base.materials.find(id);
        if (baseIt == base.materials.end()) continue;
        MaterialData state = baseIt->second;
        _TrackBuilder builder(id, out.frames);
        for (const HydraPassthroughMaterialParam &p : state.materialParams) {
            builder.SetBase(TfToken("params:" + p.name), p.fallbackValue);
        }
        for (size_t k = 0; k < frames.size(); ++k) {
            auto it = frames[k].materials.find(id);
            if (it != frames[k].materials.end()) {
                state = it->second;
            }
            for (const HydraPassthroughMaterialParam &p :
                     state.materialParams) {
                builder.Add(k, TfToken("params:" + p.name), p.fallbackValue);
            }
        }
        builder.Emit(&out.tracks);
    }

    return out;
}

PXR_NAMESPACE_CLOSE_SCOPE
