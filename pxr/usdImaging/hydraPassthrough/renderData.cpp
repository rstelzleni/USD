#include "renderData.h"

#include "pxr/usdImaging/hydraPassthrough/animationPackagingUtil.h"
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
#include "pxr/base/arch/hash.h"
#include "pxr/base/tf/hash.h"
#include "pxr/base/tf/pyLock.h"
#include "pxr/base/tf/stringUtils.h"

#include "pxr/base/vt/value.h"
#include "pxr/base/tf/staticTokens.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <optional>
#include <set>
#include <type_traits>
#include <vector>


PXR_NAMESPACE_OPEN_SCOPE

namespace HdTypeUtil = HydraPassthroughHdTypeUtil;
namespace PackagingUtil = HydraPassthroughMeshPackagingUtil;
namespace AnimUtil = HydraPassthroughAnimationPackagingUtil;

TF_DEFINE_PRIVATE_TOKENS(
    _animTokens,
    (transform)
    (visibility)
    (instance)
    (raw)
    (deindexed)
    (welded)
);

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
    if (it == _renderData.meshes.end()) {
        _renderData.meshes[id] = meshData;
        return;
    }
    if (topologyChanged) {
        // New topology: the commit resends indices, points, normals and
        // primvars (Hydra adds their dirty bits to a topology change), and
        // stale ones (removed primvars, fvar channels) must not survive.
        // The transforms only come with the commit when they are dirty,
        // which a topology change doesn't make them, so keep them; the
        // commit overwrites them if they did change.
        MeshData &existing = it->second;
        const GfMatrix4d transform = existing.transform;
        const GfMatrix4d transformInverse = existing.transformInverse;
        existing = meshData;
        existing.transform = transform;
        existing.transformInverse = transformInverse;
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

void
HydraPassthroughRenderData::SetSceneGraphInstancers(
    TfHashMap<SdfPath, SceneGraphInstancerData, TfHash> &&instancers) {
    const std::lock_guard<std::mutex> lock(_instancerMutex);
    _renderData.sceneGraphInstancers = std::move(instancers);
}

void
HydraPassthroughRenderData::RemovePrim(const SdfPath& id) {
    {
        const std::lock_guard<std::mutex> lock(_meshMutex);
        _renderData.meshes.erase(id);
    }
    {
        const std::lock_guard<std::mutex> lock(_cameraMutex);
        _renderData.cameras.erase(id);
    }
    {
        const std::lock_guard<std::mutex> lock(_lightMutex);
        _renderData.lights.erase(id);
    }
    {
        const std::lock_guard<std::mutex> lock(_materialMutex);
        _renderData.materials.erase(id);
    }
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
constexpr uint32_t _vertexLayoutFormatVersion = 2;

// Hashes fixed-width values and arrays (each preceded by its length) with
// ArchHash64, a fixed algorithm (SpookyHash V2), so the result is the same
// across runs and builds, unlike TfHash or std::hash. Assumes a
// little-endian host, as USD does.
class _StableHasher {
public:
    template <class T>
    void Append(const T &v) {
        static_assert(std::is_trivially_copyable_v<T>);
        _h = ArchHash64(reinterpret_cast<const char *>(&v), sizeof(T), _h);
    }
    void Append(const std::string &s) {
        Append(static_cast<uint64_t>(s.size()));
        _h = ArchHash64(s.data(), s.size(), _h);
    }
    void Append(const VtIntArray &a) {
        Append(static_cast<uint64_t>(a.size()));
        _h = ArchHash64(reinterpret_cast<const char *>(a.cdata()),
                        a.size() * sizeof(int32_t), _h);
    }
    uint64_t Get() const { return _h; }
private:
    uint64_t _h = 0;
};

std::string
_ComputeVertexLayoutHash(const char *mode,
                         const HydraPassthroughRenderData::MeshData &mesh)
{
    static_assert(sizeof(int) == sizeof(int32_t));
    _StableHasher h;
    h.Append(_vertexLayoutFormatVersion);
    h.Append(std::string(mode));
    h.Append(mesh.faceVertexIndices);
    h.Append(mesh.outputCorners);
    h.Append(static_cast<uint64_t>(mesh.points.GetArraySize()));
    h.Append(static_cast<uint8_t>(mesh.vertexAnimated));
    return TfStringPrintf("%s-%016llx", mode,
                          static_cast<unsigned long long>(h.Get()));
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

// Welds (or, for vertex-animated meshes, deindexes) every mesh of a raw
// extracted copy, in place.
void
_WeldRenderData(HydraPassthroughRenderData::RenderData *renderData)
{
    for (auto& meshEntry : renderData->meshes) {
        HydraPassthroughRenderData::MeshData &mesh = meshEntry.second;
        if (mesh.vertexAnimated) {
            // See MeshData::vertexAnimated.
            PackagingUtil::DeindexMesh(&mesh);
        } else {
            PackagingUtil::WeldMesh(&mesh, &mesh.outputCorners);
        }
        mesh.vertexLayoutHash = _ComputeVertexLayoutHash("welded", mesh);
    }
}

} // anonymous namespace

HydraPassthroughRenderData::RenderData
HydraPassthroughRenderData::ExtractRenderDataCopy() const {
    // Extraction can take a while (copying, deindexing or welding a large
    // scene), so let other Python threads run. Does nothing when called
    // without the GIL. Nothing copied under the mutexes below may need the
    // GIL (e.g. a VtValue holding a Python object): Python-facing getters
    // take the same mutexes while holding it.
    TF_PY_ALLOW_THREADS_IN_SCOPE();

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
        // Any prim, not only meshes (the loop below is mesh-only).
        renderData.hasTimeVaryingData = !_timeVaryingLocators.empty();
        for (auto& meshEntry : renderData.meshes) {
            auto it = _timeVaryingLocators.find(meshEntry.first);
            meshEntry.second.vertexAnimated =
                it != _timeVaryingLocators.end() &&
                _IsVertexAnimated(meshEntry.second, it->second);
        }
    }
    for (auto& meshEntry : renderData.meshes) {
        meshEntry.second.vertexLayoutHash =
            _ComputeVertexLayoutHash("raw", meshEntry.second);
    }
    return renderData;
}

HydraPassthroughRenderData::RenderData
HydraPassthroughRenderData::ExtractDeindexedRenderDataCopy() const {
    TF_PY_ALLOW_THREADS_IN_SCOPE(); // See ExtractRenderDataCopy.

    RenderData renderData = ExtractRenderDataCopy();
    for (auto& meshEntry : renderData.meshes) {
        PackagingUtil::DeindexMesh(&meshEntry.second);
        meshEntry.second.vertexLayoutHash =
            _ComputeVertexLayoutHash("deindexed", meshEntry.second);
    }
    return renderData;
}

HydraPassthroughRenderData::RenderData
HydraPassthroughRenderData::ExtractWeldedRenderDataCopy() const {
    TF_PY_ALLOW_THREADS_IN_SCOPE(); // See ExtractRenderDataCopy.

    RenderData renderData = ExtractRenderDataCopy();
    _WeldRenderData(&renderData);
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

/////////////////////////////////////////////////////////////////////
// Begin Animation Code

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

HydraPassthroughRenderData::FrameSamples &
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
    MeshSample &sample = _CurrentFrame().meshes[id];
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
    MeshSample &sample = _CurrentFrame().meshes[id];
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

bool
HydraPassthroughRenderData::HasTimeVaryingData() const
{
    const std::lock_guard<std::mutex> lock(_timeVaryingMutex);
    return !_timeVaryingLocators.empty();
}

SdfPathVector
HydraPassthroughRenderData::GetTopologyChangedIds() const
{
    const std::lock_guard<std::mutex> lock(_recordingMutex);
    return SdfPathVector(_topologyChanged.begin(), _topologyChanged.end());
}


std::vector<VtValue>
HydraPassthroughRenderData::AnimationTrack::GetValues() const
{
    return AnimUtil::UnpackTrackValues(*this);
}

HydraPassthroughRenderData::AnimationData
HydraPassthroughRenderData::ExtractAnimationCopy(const TfToken& mode) const
{
    TF_PY_ALLOW_THREADS_IN_SCOPE(); // See ExtractRenderDataCopy.

    // The mode is validated here; the packaging util trusts its inputs.
    const bool isWelded = mode == _animTokens->welded;
    if (mode != _animTokens->raw && mode != _animTokens->deindexed &&
        !isWelded) {
        TF_CODING_ERROR("Unsupported animation extraction mode '%s'",
                        mode.GetText());
        return {};
    }

    // Snapshot the recorded samples, and the base data they apply to.
    std::vector<FrameSamples> frames;
    std::set<SdfPath> topologyChanged;
    {
        const std::lock_guard<std::mutex> lock(_recordingMutex);
        frames = _frames;
        topologyChanged = _topologyChanged;
    }

    // Raw base for overlaying samples; welded base meshes provide the
    // weld mapping.
    const RenderData base = ExtractRenderDataCopy();
    std::optional<RenderData> weldLayout;
    if (isWelded) {
        // From the same snapshot as base, so the weld mapping matches it.
        weldLayout = base;
        _WeldRenderData(&*weldLayout);
    }

    return AnimUtil::PackageAnimation(
            base, frames, topologyChanged,
            /* deindex = */ mode != _animTokens->raw,
            weldLayout ? &*weldLayout : nullptr,
            [&](const SdfPath& id) -> std::optional<MeshData> {
                const std::lock_guard<std::mutex> lock(_meshMutex);
                auto mIt = _renderData.meshes.find(id);
                if (mIt == _renderData.meshes.end()) return std::nullopt;
                return mIt->second;
            });
}

// End Animation Code
/////////////////////////////////////////////////////////////////////

PXR_NAMESPACE_CLOSE_SCOPE
