// Animation recording and extraction for HydraPassthroughRenderData: the
// recording context written by syncs and resource commits while the render
// manager steps through a frame range, and ExtractAnimationCopy, which
// pivots the recorded frames into per-property tracks.

#include "renderData.h"

#include "pxr/usdImaging/hydraPassthrough/meshPackagingUtil.h"

#include "pxr/base/tf/diagnosticLite.h"
#include "pxr/base/tf/staticTokens.h"
#include "pxr/base/vt/value.h"
#include "pxr/imaging/hd/tokens.h"

#include "pxr/base/gf/half.h"
#include "pxr/base/gf/matrix2d.h"
#include "pxr/base/gf/matrix2f.h"
#include "pxr/base/gf/matrix3d.h"
#include "pxr/base/gf/matrix3f.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/gf/matrix4f.h"
#include "pxr/base/gf/quatd.h"
#include "pxr/base/gf/quatf.h"
#include "pxr/base/gf/quath.h"
#include "pxr/base/gf/vec2d.h"
#include "pxr/base/gf/vec2f.h"
#include "pxr/base/gf/vec2h.h"
#include "pxr/base/gf/vec3d.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/gf/vec3h.h"
#include "pxr/base/gf/vec4d.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/base/gf/vec4h.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <type_traits>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

namespace PackagingUtil = HydraPassthroughMeshPackagingUtil;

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
// and a track of rounding noise is not animation. Everything else compares
// exactly, as do non-finite components (NaN, infinities).
constexpr double _dedupeRtol = 1e-5;
constexpr double _dedupeAtol = 1e-6;

template <class S>
bool
_CloseComponents(const S *a, const S *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        const double x = a[i], y = b[i];
        if (x == y) continue;
        // inf - finite is inf, which the bound below (also inf) would
        // accept.
        if (!std::isfinite(x) || !std::isfinite(y)) return false;
        if (!(std::abs(x - y) <=
              std::max(_dedupeAtol,
                       _dedupeRtol * std::max(std::abs(x), std::abs(y))))) {
            return false;
        }
    }
    return true;
}

// _Close(a, b): component-wise closeness for each supported type.
template <class S>
std::enable_if_t<std::is_floating_point_v<S> || std::is_same_v<S, GfHalf>,
                 bool>
_Close(const S &a, const S &b)
{
    return _CloseComponents(&a, &b, 1);
}

template <class V>
auto
_Close(const V &a, const V &b) -> decltype(a.data(), bool())
{
    constexpr size_t n = sizeof(V) / sizeof(*a.data());
    return _CloseComponents(a.data(), b.data(), n);
}

template <class Q>
auto
_Close(const Q &a, const Q &b) -> decltype(a.GetImaginary(), bool())
{
    const auto ra = a.GetReal(), rb = b.GetReal();
    return _CloseComponents(&ra, &rb, 1) &&
           _Close(a.GetImaginary(), b.GetImaginary());
}

template <class T>
bool
_CloseAs(const VtValue &a, const VtValue &b, bool *handled)
{
    if (a.IsHolding<T>() && b.IsHolding<T>()) {
        *handled = true;
        return _Close(a.UncheckedGet<T>(), b.UncheckedGet<T>());
    }
    if (a.IsHolding<VtArray<T>>() && b.IsHolding<VtArray<T>>()) {
        *handled = true;
        const VtArray<T> &x = a.UncheckedGet<VtArray<T>>();
        const VtArray<T> &y = b.UncheckedGet<VtArray<T>>();
        if (x.size() != y.size()) return false;
        for (size_t i = 0; i < x.size(); ++i) {
            if (!_Close(x[i], y[i])) {
                return false;
            }
        }
        return true;
    }
    return false;
}

template <class... Ts>
bool
_CloseAsAny(const VtValue &a, const VtValue &b)
{
    bool handled = false;
    bool close = false;
    // Stops at the first type that matches.
    (void)((close = _CloseAs<Ts>(a, b, &handled), handled) || ...);
    return handled && close;
}

bool
_DedupeEqual(const VtValue &a, const VtValue &b)
{
    if (a == b) return true;
    return _CloseAsAny<
        float, double, GfHalf,
        GfVec2f, GfVec3f, GfVec4f,
        GfVec2d, GfVec3d, GfVec4d,
        GfVec2h, GfVec3h, GfVec4h,
        GfMatrix2f, GfMatrix3f, GfMatrix4f,
        GfMatrix2d, GfMatrix3d, GfMatrix4d,
        GfQuatf, GfQuatd, GfQuath>(a, b);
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
            _FillMissing(&values,
                         baseIt != _base.end() ? baseIt->second : VtValue());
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
    // A property can be missing at some frames, e.g. a material parameter
    // that appears or disappears during the range. A missing frame holds
    // the previous frame's value, or the base value before the first
    // sample. A property with no base value holds its first sample
    // backwards, since the client has nothing else to show.
    static void _FillMissing(std::vector<VtValue> *values,
                             const VtValue &base) {
        VtValue held = base;
        if (held.IsEmpty()) {
            for (const VtValue &v : *values) {
                if (!v.IsEmpty()) {
                    held = v;
                    break;
                }
            }
        }
        for (VtValue &v : *values) {
            if (v.IsEmpty()) {
                v = held;
            } else {
                held = v;
            }
        }
    }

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
