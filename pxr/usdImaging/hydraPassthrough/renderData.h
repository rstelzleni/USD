#ifndef PXR_USD_IMAGING_HYDRA_PASSTHROUGH_RENDER_DATA_H
#define PXR_USD_IMAGING_HYDRA_PASSTHROUGH_RENDER_DATA_H

#include "pxr/pxr.h"

#include "pxr/usdImaging/hydraPassthrough/materialParam.h"
#include "pxr/usdImaging/hydraPassthrough/meshTopology.h"
#include "pxr/usdImaging/hydraPassthrough/resourceRegistry.h"
#include "pxr/usdImaging/hydraPassthrough/textureDescriptor.h"
#include "pxr/imaging/hd/enums.h"
#include "pxr/imaging/hd/dataSourceLocator.h"

#include "pxr/usd/sdf/path.h"

#include "pxr/base/gf/matrix4f.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/gf/range1f.h"
#include "pxr/base/gf/vec2f.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/tf/declarePtrs.h"
#include "pxr/base/tf/hashmap.h"
#include "pxr/base/vt/array.h"
#include "pxr/base/vt/types.h"
#include "pxr/base/vt/dictionary.h"
#include "pxr/base/vt/value.h"

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

class HdCamera;
class HydraPassthroughFvarTopologyTracker;

TF_DECLARE_REF_PTRS(HydraPassthroughRenderData);

class HydraPassthroughRenderData :
    public TfRefBase,
    public TfWeakBase
{
public:

    // See also HdSt resourceBinder.cpp for data we might need to add here, and
    // to the mesh. It's intended to handle mapping data onto the GPU, but
    // there's more computation done there, especially around instancing and
    // GL type mapping
    struct PrimvarData {
        PrimvarData() = default;
        PrimvarData(const VtValue& d) : data(d) {}
        PrimvarData(const VtValue& d, HdInterpolation interpolation) 
            : data(d), interpolation(interpolation) {}

        VtValue data;
        HdInterpolation interpolation = HdInterpolationConstant;

        // The type that would be used in glsl code.
        //
        // Or possibly the hlsl type? We could add this for clients, but there's
        // a question in my mind about types here. For instance, if hdst would have
        // used uint for a primvar, but we provide the output data as int, the client
        // would need to do a conversion. Do we want to suggest that? And if so, is
        // this the right way to communicate it?
        //
        // Also applies to things like float vs double, dmat vs mat, etc.
        // TfToken glslType;
    };

    // Face Varying primvars may not share the topology of the mesh's
    // faceVertexIndices. 
    //
    // UVs are a common example, they may be discontinuous across UV seams so
    // they need their own indices. 
    //
    // To support this we have this structure for face varying channels. Each
    // channel has its own set of indices, and a list of primvars that use that
    // channel. For instance, if we have st and st2 primvars that both use the
    // same topology, we would have one channel with the indices for the
    // topology, and both st and st2 would be listed as primvars that use that
    // channel.
    //
    // It would look like this:
    //
    //   faceVaryingChannels: [
    //     { channel: 0, indices: [...], primvars: ["st", "st2"] }
    //   ]
    struct FaceVaryingChannel {
        int channel = 0;
        VtValue indices;
        std::vector<TfToken> primvars;
    };

    // A geom subset binds a material to a subset of a mesh's faces. This
    // holds one subset as recorded at sync time: the authored (coarse) face
    // indices it covers, already sanitized by
    // HydraPassthroughMeshTopology::SanitizeGeomSubsets (out-of-range and
    // duplicate faces removed, empty subsets dropped). Faces not covered by
    // any subset are drawn with the mesh's own materialId.
    struct GeomSubsetData {
        SdfPath id;
        SdfPath materialId;
        VtIntArray faceIndices;
    };

    // A partial material binding in renderer terms: draw the contiguous
    // range of the mesh's index buffer [start, start + count) with
    // materialId. start and count are in index elements (three values per
    // triangle), matching three.js geometry group conventions.
    //
    // Draw groups are only populated in extracted copies (see
    // ExtractRenderDataCopy and friends), which reorder the mesh's
    // primitives so that each geom subset occupies a contiguous range.
    // Every group has a concrete materialId; faces in no subset get a
    // group with the mesh's materialId. An empty drawGroups means the
    // whole mesh is drawn with the mesh's materialId.
    struct DrawGroup {
        SdfPath materialId;
        int start = 0;
        int count = 0;
    };

    class MeshData {
    public:
        SdfPath id;
        SdfPath materialId;
        bool visible{true};
        bool doubleSided{false};
        GfMatrix4d transform = GfMatrix4d(1.0);
        GfMatrix4d transformInverse = GfMatrix4d(1.0);
        VtValue points;
        VtValue normals;
        // Triangulated indices, three per triangle, always. Note though
        // that primitiveParam and edgeIndices hold one entry per fine
        // *primitive*, which is not always one triangle: quads (from
        // quadrangulation or catmark/bilinear refinement) are split into
        // two consecutive triangles here (HdMeshTriQuadBuilder order), so
        // each of their entries covers six indices instead of three.
        VtIntArray faceVertexIndices;
        VtValue primitiveParam;
        VtValue edgeIndices;
        TfHashMap<TfToken, PrimvarData, TfToken::HashFunctor> primvars;
        std::vector<FaceVaryingChannel> faceVaryingChannels;

        // Geom subsets recorded at sync time, in authored face indices.
        // Extraction converts these into drawGroups; clients should use
        // drawGroups for material binding and can treat these as
        // provenance (e.g. mapping a draw group back to the subset prim).
        std::vector<GeomSubsetData> geomSubsets;

        // Per-material index buffer ranges; see DrawGroup. Populated only
        // in extracted copies, and only for meshes with geom subsets.
        std::vector<DrawGroup> drawGroups;

        // Populated only in extracted copies.
        //
        // vertexAnimated: the mesh has time-varying vertex data (points,
        // normals or non-constant primvars, including skinned points).
        // Such meshes are never welded: a weld key built from base values
        // could merge corners that diverge later, so the welded copy
        // deindexes them instead.
        //
        // vertexLayoutHash: content hash of the vertex layout (extraction
        // mode, index buffer, corner mapping, vertex count, format
        // version). Animation tracks carry vertex data in this layout, so
        // they only apply to a base mesh with the same hash; clients and
        // caches should check it. It is stable across runs and builds
        // (ArchHash64), but can change for the same mesh when the scene
        // description or the extraction code changes.
        bool vertexAnimated{false};
        std::string vertexLayoutHash;

        // Extraction only, not wrapped: for each output vertex, the corner
        // its values come from (see WeldMesh). Empty means one vertex per
        // corner (deindexed) or the raw layout.
        VtIntArray outputCorners;

        // Instancing. If instancerId is non-empty this mesh is an instancing
        // prototype and should be drawn once per entry in instanceTransforms.
        // The full local-to-world for instance i is, in Gf's row-vector
        // convention:
        //
        //   world = transform * instanceTransforms[i]
        //
        // i.e. the mesh's own transform applies first, then the instance
        // transform. Column-vector clients (e.g. threejs) use the transposed
        // matrices multiplied in the reverse order.
        //
        // An instanced mesh whose instances are all hidden (or masked out)
        // has a non-empty instancerId and an empty instanceTransforms, and
        // should not be drawn. Nested instancing arrives here already
        // flattened, ordered outer-major.
        SdfPath instancerId;
        VtMatrix4dArray instanceTransforms;

        // For each entry in instanceTransforms, the instance index at the
        // instancer level closest to the prototype. For a point instancer
        // prototype this is the index into the authored point arrays
        // (masked/invisible instances are omitted without renumbering), so
        // a drawn instance can be mapped back to a specific point for
        // picking or debugging. With nested instancers only the innermost
        // level is identified.
        VtIntArray instanceIndices;

        // Instance-interpolation primvars (e.g. a displayColor authored on
        // a point instancer), with values gathered per drawn instance so
        // each array is parallel to instanceTransforms. The
        // transform-building primvars (hydra:instanceTranslations/
        // Rotations/Scales/Transforms) are excluded because they are
        // already baked into instanceTransforms. When nested instancers
        // author the same primvar, the level closest to the prototype wins.
        //
        // As in HdSt, a primvar on the mesh itself (any interpolation,
        // including generated ones such as computed normals) takes
        // precedence over an instance primvar of the same name. Extracted
        // copies omit those shadowed instance primvars, so clients can
        // apply every entry here without checking primvars for conflicts.
        TfHashMap<TfToken, PrimvarData, TfToken::HashFunctor> instancePrimvars;

        // Not wrapped to python, valid only so long as the rprim mesh exists
        //
        // We need this only to populate the face varying primvar index channels
        HydraPassthroughFvarTopologyTracker *fvarTopologyTracker = nullptr;
    };

    /// Data describing a scene graph instancer
    ///
    /// This exists to map drawn instances of native (scene graph) instancing
    /// back to the scene prims that authored them, primarily for picking in
    /// debug renders. Point instancers do not appear here; for those,
    /// MeshData::instanceIndices already identifies the authored point on the
    /// point instancer prim (the mesh's instancerId).
    ///
    /// Clients should check to see if a picked mesh has a
    /// SceneGraphInstancerData object, and if so, use this to map to the
    /// picked source prim.
    class SceneGraphInstancerData {
    public:
        SdfPath id;

        // For each instance index (the values reported in the prototype
        // meshes' instanceIndices), the stage path of the original
        // instanceable prim that was aggregated into that instance. So for
        // drawn instance k of a prototype mesh m:
        //
        //   instanceOriginPaths.at(m.instanceIndices[k])
        //
        // is the scene prim that instance came from.
        std::map<int, SdfPath> instanceOriginPaths;
    };

    class MaterialData {
    public:
        SdfPath id;
        enum class MaterialType {
            Unknown,
            PreviewSurface,
            Volume,
            Other
        };
        MaterialType type = MaterialType::Unknown;
        TfToken tag = TfToken();
        VtDictionary materialMetadata;
        // These are copies of the data from HydraPassthroughMaterial, copied
        // because we are not in control of the lifetime of that Sprim.
        std::vector<HydraPassthroughMaterialParam> materialParams;
        std::vector<HydraPassthroughTextureDescriptor> textureDescriptors;
    };

    class CameraData {
    public:
        SdfPath id;
        GfMatrix4d transform = GfMatrix4d(1.0);
        GfMatrix4d projectionMatrix = GfMatrix4d(1.0);
        enum class Projection {
            Perspective,
            Orthographic
        };
        Projection projection = Projection::Perspective;
        float horizontalAperture = 0.0f; // in world units
        float verticalAperture = 0.0f;   // in world units
        float horizontalApertureOffset = 0.0f; // in world units
        float verticalApertureOffset = 0.0f;   // in world units
        float focalLength = 0.0f; // in world units
        GfRange1f clippingRange = GfRange1f(0.1f, 1000.0f); // in world units
        std::vector<GfVec4d> clipPlanes;
        float fStop = 0.0f;
        float focusDistance = 0.0f; // in world units
        bool focusOn = false;
        float dofAspect = 1.0f;
        int splitDiopterCount = 0;
        float splitDiopterAngle = 0.0f;
        float splitDiopterOffset1 = 0.0f;
        float splitDiopterWidth1 = 0.0f;
        float splitDiopterFocusDistance1 = 0.0f;
        float splitDiopterOffset2 = 0.0f;
        float splitDiopterWidth2 = 0.0f;
        float splitDiopterFocusDistance2 = 0.0f;
        double shutterOpen = 0.0;
        double shutterClose = 0.0;
        float linearExposureScale = 0.0f;
        TfToken lensDistortionType;
        float lensDistortionK1 = 0.0f;
        float lensDistortionK2 = 0.0f;
        GfVec2f lensDistortionCenter = GfVec2f(0.0f);
        float lensDistortionAnaSq = 1.0f;
        GfVec2f lensDistortionAsym = GfVec2f(0.0f);
        float lensDistortionScale = 1.0f;
        float lensDistortionIor = 0.0f;
        enum class WindowPolicy {
            MatchVertically,
            MatchHorizontally,
            Fit,
            Crop,
            None
        };
        WindowPolicy windowPolicy = WindowPolicy::Fit;
    };

    /// Data for a single UsdLux light, captured at sync time.
    ///
    /// The transform is the light's full local-to-world matrix. Lights
    /// follow UsdLux orientation conventions: rect, disk, and distant
    /// lights emit down the local -Z axis (so a distant light's world
    /// direction is the transformed -Z), cylinder lights run along the
    /// local X axis, and sphere lights are omnidirectional.
    ///
    /// Parameter semantics are passed through, not interpreted. Clients
    /// are expected to combine them per UsdLux: the overall scale is
    /// intensity * 2^exposure, color is tinted by the blackbody
    /// temperature only when enableColorTemperature is set, and normalize
    /// divides emitted power by the light's surface area. Fields only
    /// meaningful for some light types are noted below; for other types
    /// they hold their schema defaults and should be ignored.
    class LightData {
    public:
        SdfPath id;
        enum class Type {
            Unknown,
            Cylinder,
            Disk,
            Distant,
            Dome,
            Rect,
            Sphere
        };
        Type type = Type::Unknown;
        bool visible = true;
        GfMatrix4d transform = GfMatrix4d(1.0);

        // Common light parameters
        float intensity = 1.0f;
        float exposure = 0.0f;
        GfVec3f color = GfVec3f(1.0f);
        bool enableColorTemperature = false;
        float colorTemperature = 6500.0f; // in kelvin
        bool normalize = false;
        float diffuse = 1.0f;
        float specular = 1.0f;

        // Shape parameters. Sizes are as authored, in the light's local
        // space; apply the light's transform (including any scale) to get
        // world-space dimensions.
        float radius = 0.5f;       // sphere, disk, cylinder
        float length = 1.0f;       // cylinder
        float width = 1.0f;        // rect
        float height = 1.0f;       // rect
        float angle = 0.53f;       // distant; angular diameter in degrees
        bool treatAsPoint = false; // sphere
        bool treatAsLine = false;  // cylinder
        std::string textureFile;   // dome, rect; resolved asset path
        TfToken textureFormat;     // dome; e.g. "latlong"

        // Shaping parameters (UsdLux ShapingAPI)
        float shapingFocus = 0.0f;
        GfVec3f shapingFocusTint = GfVec3f(0.0f);
        float shapingConeAngle = 90.0f;   // in degrees, 90 = no cone
        float shapingConeSoftness = 0.0f;
        std::string shapingIesFile;       // resolved asset path
        float shapingIesAngleScale = 0.0f;
        bool shapingIesNormalize = false;

        // Shadow parameters (UsdLux ShadowAPI)
        bool shadowEnable = true;
        GfVec3f shadowColor = GfVec3f(0.0f);
        float shadowDistance = -1.0f;
        float shadowFalloff = -1.0f;
        float shadowFalloffGamma = 1.0f;
    };

    /// The main render contents, as a type that is copyable in c++
    /// and python.
    class RenderData {
    public:
        TfHashMap<SdfPath, MeshData, TfHash> meshes;
        TfHashMap<SdfPath, CameraData, TfHash> cameras;
        TfHashMap<SdfPath, LightData, TfHash> lights;
        TfHashMap<SdfPath, MaterialData, TfHash> materials;
        TfHashMap<SdfPath, SceneGraphInstancerData, TfHash> sceneGraphInstancers;

        // Populated only in extracted copies.
        // See HydraPassthroughRenderData::HasTimeVaryingData.
        bool hasTimeVaryingData = false;

        const MeshData* GetMesh(const SdfPath& id) const;
        size_t GetMeshCount() const;
        const MeshData* GetMeshByIndex(size_t index) const;
        const CameraData* GetCamera(const SdfPath& id) const;
        size_t GetCameraCount() const;
        const CameraData* GetCameraByIndex(size_t index) const;
        const LightData* GetLight(const SdfPath& id) const;
        size_t GetLightCount() const;
        const LightData* GetLightByIndex(size_t index) const;
        const MaterialData* GetMaterial(const SdfPath& id) const;
        size_t GetMaterialCount() const;
        const MaterialData* GetMaterialByIndex(size_t index) const;
        const SceneGraphInstancerData* GetSceneGraphInstancer(const SdfPath& id) const;
        size_t GetSceneGraphInstancerCount() const;
        const SceneGraphInstancerData* GetSceneGraphInstancerByIndex(size_t index) const;

        // Ids of all items, in the same order as the ByIndex getters.
        // Prefer iterating these and looking items up by id: each ByIndex
        // call walks the hash map from the start, so iterating with them
        // is quadratic.
        SdfPathVector GetMeshIds() const;
        SdfPathVector GetCameraIds() const;
        SdfPathVector GetLightIds() const;
        SdfPathVector GetMaterialIds() const;
        SdfPathVector GetSceneGraphInstancerIds() const;
    };

    /// One animated property of one object over a frame range.
    ///
    /// id is the object's Hydra id, as in the render data. property names
    /// the field to update: "transform", "visibility", "points", "normals"
    /// (authored normals or computed smoothNormals), "primvars:<name>",
    /// "instanceTransforms", "instanceIndices", "instancePrimvars:<name>",
    /// camera and light field names (e.g. "focalLength", "intensity"), or
    /// "params:<name>" for material parameters. GetValues() returns one
    /// value per frame. Vertex data uses the same layout as the extraction
    /// mode's base meshes.
    ///
    /// Numeric values are stored as one flat array for the whole track, so
    /// a client gets them in one piece (one zero-copy numpy view in
    /// Python): buffer holds a VtArray<T> of frames.size() x
    /// elementsPerFrame elements, frame after frame, for T a number,
    /// vector, matrix, quaternion, dual quaternion, GfRange or GfRect2i
    /// type (ranges and rects are stored min then max). Quaternions are
    /// stored (i, j, k, real), as are quaternion primvars, which Hydra
    /// delivers as GfVec4f. A track gets a buffer when every frame holds
    /// a T, or every frame holds a VtArray<T> of the same non-zero length.
    /// Other tracks keep one VtValue per frame in values instead, and
    /// buffer is empty: strings, tokens, asset paths, GfInterval, arrays
    /// whose length changes during the range or is 0, and frames of mixed
    /// types or without a value.
    ///
    /// interpolation is "step" for discrete values (visibility, instance
    /// indices, booleans, integers, tokens and strings) and "linear"
    /// otherwise. Matrix-valued tracks (transform, instanceTransforms)
    /// must not be interpolated element-wise: "linear" on a matrix means
    /// decompose into translation, rotation and scale, lerp translation
    /// and scale, and slerp rotation (shortest path).
    ///
    /// Tracks are dense over the recorded frames, except that a property
    /// whose value is the same at every frame is either omitted (when it
    /// equals the base value) or collapsed to one "step" sample at the
    /// first frame (when it differs from the base). "The same" allows a
    /// relative 1e-5 / absolute 1e-6 difference per floating-point
    /// component (re-evaluation rounding noise); other values and NaN
    /// compare exactly.
    class AnimationTrack {
    public:
        SdfPath id;
        TfToken property;
        std::vector<double> frames;
        TfToken interpolation;

        // All frames' values in one VtArray (frames x elementsPerFrame),
        // or empty. See the class comment.
        VtValue buffer;
        // Elements per frame in buffer: 1 when each frame's value is a
        // single element (e.g. transform), the array length when it is an
        // array (e.g. points). Never 0 with a buffer; 0 without one.
        size_t elementsPerFrame = 0;
        // Whether each frame's value is an array (so GetValues returns
        // VtArray<T> slices rather than single T values). A one-element
        // array per frame and a single value per frame both have
        // elementsPerFrame 1; this tells them apart.
        bool frameValuesAreArrays = false;
        // One value per frame, only for tracks without a buffer.
        std::vector<VtValue> values;

        // One value per frame, rebuilt from buffer when there is one: a
        // copy of all of the track's data on each call. Prefer buffer.
        std::vector<VtValue> GetValues() const;
    };

    /// Tracks for one recorded frame range; see RenderAnimation on the
    /// render manager. Applying every track's value at a frame to the base
    /// render data gives the render at that frame.
    class AnimationData {
    public:
        std::vector<double> frames;
        std::vector<AnimationTrack> tracks;

        // Meshes whose topology changed during the range. Their vertex
        // data (points, normals, primvars) has no tracks: the base
        // topology and vertex data are held.
        SdfPathVector topologyChangedIds;
    };

    // Animation recording state; see BeginRecording. Public only so
    // HydraPassthroughAnimationPackagingUtil can read the recorded frames;
    // not client API.
    struct MeshSample {
        MeshData data;
        std::set<TfToken> fields;
    };
    struct FrameSamples {
        double time = 0.0;
        TfHashMap<SdfPath, MeshSample, TfHash> meshes;
        TfHashMap<SdfPath, CameraData, TfHash> cameras;
        TfHashMap<SdfPath, LightData, TfHash> lights;
        TfHashMap<SdfPath, MaterialData, TfHash> materials;
    };

    static HydraPassthroughRenderDataRefPtr New() {
        return TfCreateRefPtr(new HydraPassthroughRenderData());
    }

    ~HydraPassthroughRenderData() = default;

    /// Publish a mesh's sync-time data.
    ///
    /// A mesh's data arrives two ways: Sync() sets visibility, instancing
    /// and the like, and the resource registry commit, which runs after
    /// Sync(), sets transform, points, indices and primvars; it only sends
    /// what is dirty. With topologyChanged the entry is replaced, keeping
    /// the committed data a topology change doesn't dirty (the
    /// transforms). Otherwise only the fields Sync() sets are replaced
    /// and the committed data is kept, so a re-sync doesn't drop it.
    void AddMesh(const SdfPath& id,
                 const MeshData& meshData,
                 bool topologyChanged = true);

    void AddCamera(const HdCamera* camera);

    void AddLight(const SdfPath& id,
                  const LightData& lightData);

    void AddMaterial(const SdfPath& id,
                     const MaterialData& materialData);

    void AddSceneGraphInstancer(const SdfPath& id,
                                const SceneGraphInstancerData& instancerData);

    /// Replace all scene graph instancers (the render manager gathers them
    /// from the whole scene after each render).
    void SetSceneGraphInstancers(
        TfHashMap<SdfPath, SceneGraphInstancerData, TfHash> &&instancers);

    /// Remove a prim's entry (mesh, camera, light or material) when Hydra
    /// destroys the prim, so the render data only holds prims in the
    /// render index. A render data object held after the render manager's
    /// Cleanup() is therefore empty; extract copies before cleaning up.
    void RemovePrim(const SdfPath& id);

    /// Time-varying locators per prim (Hydra ids), as found by the render
    /// manager's probe. Extraction uses them to keep meshes with animated
    /// vertex data out of welding (see MeshData::vertexAnimated), and
    /// HasTimeVaryingData reports whether there are any.
    void SetTimeVaryingLocators(
        std::map<SdfPath, HdDataSourceLocatorSet> &&locators);

    /// Whether a RenderAnimation of the rendered stage may produce tracks:
    /// whether the render manager's probe found any data Hydra synced that
    /// may vary over time. False means no tracks. True is conservative:
    /// an attribute with several time samples counts even if they are all
    /// equal, and RenderAnimation then produces no tracks for it.
    /// Animation on prims Hydra doesn't sync (e.g. guide purpose) doesn't
    /// count.
    ///
    /// Only meaningful after a successful Render: it is false before. It
    /// describes the stage as it was when this manager first rendered it;
    /// the probe doesn't run again for later edits to the same stage.
    /// Extracted copies carry it (RenderData::hasTimeVaryingData).
    bool HasTimeVaryingData() const;

    /// Animation recording.
    ///
    /// While recording, prim syncs and resource commits write the values
    /// that changed into the current frame's samples instead of the render
    /// data, so the render data keeps the base render. BeginRecording
    /// discards previous samples; BeginFrame starts the samples for one
    /// time code.
    void BeginRecording();
    void BeginFrame(double time);
    void EndRecording();
    bool IsRecording() const;

    /// Record a mesh's sync-time values for the current frame. fields
    /// names what changed: "visibility" and/or "instance".
    void AddMeshSample(const SdfPath& id,
                       const MeshData& meshData,
                       const TfTokenVector& fields);

    /// Record that a mesh's topology changed while recording. Meshes not in
    /// the base render (prims that appear during the range) are ignored.
    /// Returns true the first time for a mesh in this recording.
    bool MarkTopologyChanged(const SdfPath& id);

    /// Meshes marked by MarkTopologyChanged in the current or last
    /// recording, sorted.
    SdfPathVector GetTopologyChangedIds() const;

    /// Extract tracks for the recorded frames. mode is "raw", "deindexed"
    /// or "welded": vertex data is in the layout of the matching
    /// Extract*RenderDataCopy (welded tracks reuse the base mesh's weld
    /// mapping; vertex-animated meshes are deindexed in both).
    ///
    /// Threads: the Extract* calls release the GIL. Separate render
    /// managers may render and extract concurrently, but one manager's
    /// render data must not be extracted while that manager renders or
    /// cleans up, and the live getters (GetMesh and friends) return
    /// pointers into it: use them from the thread that renders.
    AnimationData ExtractAnimationCopy(const TfToken& mode) const;

    /// Copy a potentially computed primvar source value into the render data.
    void CopyPrimvarBufferSource(
            const SdfPath& id,
            HdBufferSourceSharedPtr const &source,
            HydraPassthroughResourceRegistry::PrimvarSourceType sourceType,
            HdInterpolation interpolation = HdInterpolation::HdInterpolationCount);

    /// Extract a copy of the contained RenderData.
    ///
    /// This copy does not have mutexes, and is just a snapshot of the
    /// data at a point in time. It is useful for extracting python
    /// copies that will exist and be cachable even after the render
    /// manager has performed its cleanup.
    ///
    /// In this and the other extracted copies, meshes with geom subsets
    /// have their primitives reordered so each subset is a contiguous
    /// range of the index buffer, published as per-material drawGroups;
    /// see MeshData::drawGroups. Meshes without subsets are unchanged.
    RenderData ExtractRenderDataCopy() const;

    /// Extract a copy of the contained RenderData with all mesh primvars
    /// de-indexed into per-corner (face-varying) buffers.
    ///
    /// Renderers that support only a single index buffer per mesh (e.g.
    /// three.js) cannot combine vertex-indexed positions with separately
    /// indexed face-varying primvars like uvs. In this copy every
    /// non-constant primvar of each mesh, along with the points, holds
    /// one value per corner of faceVertexIndices, in corner order.
    /// Expanded primvars report faceVarying interpolation, the
    /// faceVaryingChannels are consumed (cleared), and faceVertexIndices
    /// becomes the identity, so the geometry can be used non-indexed.
    ///
    /// For refined (subdivided) buffers this also drops the unused coarse
    /// values that OpenSubdiv keeps at the start of each buffer.
    RenderData ExtractDeindexedRenderDataCopy() const;

    /// Extract a copy of the contained RenderData with each mesh welded
    /// into a single-index layout.
    ///
    /// This produces the same renderer-facing contract as
    /// ExtractDeindexedRenderDataCopy — one shared index buffer, all
    /// non-constant primvars parallel to points — but with the minimal
    /// vertex count: corners share an output vertex unless one of their
    /// attributes genuinely differs (a uv seam, a uniform value change),
    /// so buffer sizes stay close to plain indexed geometry instead of
    /// tripling. Face-varying data welds by channel indices where they
    /// exist (refined meshes) and by exact bitwise value equality
    /// otherwise; there is no epsilon. Expanded primvars report vertex
    /// interpolation.
    RenderData ExtractWeldedRenderDataCopy() const;

    // Duplicate some api from RenderData. This is for the contained
    // instance of render data, and is protected by the mutexes.
    size_t GetMeshCount() const;
    const MeshData* GetMesh(const SdfPath& id) const;
    const MeshData* GetMeshByIndex(size_t index) const;
    const CameraData* GetCamera(const SdfPath& id) const;
    size_t GetCameraCount() const;
    const CameraData* GetCameraByIndex(size_t index) const;
    const LightData* GetLight(const SdfPath& id) const;
    size_t GetLightCount() const;
    const LightData* GetLightByIndex(size_t index) const;
    const MaterialData* GetMaterial(const SdfPath& id) const;
    size_t GetMaterialCount() const;
    const MaterialData* GetMaterialByIndex(size_t index) const;
    const SceneGraphInstancerData* GetSceneGraphInstancer(const SdfPath& id) const;
    size_t GetSceneGraphInstancerCount() const;
    const SceneGraphInstancerData* GetSceneGraphInstancerByIndex(size_t index) const;
    SdfPathVector GetMeshIds() const;
    SdfPathVector GetCameraIds() const;
    SdfPathVector GetLightIds() const;
    SdfPathVector GetMaterialIds() const;
    SdfPathVector GetSceneGraphInstancerIds() const;
    // End duplicate api

private:
    HydraPassthroughRenderData() = default;

    // Mutexes for accessing data containers.
    //
    // Sync is multithreaded, so we need to handle concurrent access to our
    // data structures.
    mutable std::mutex _meshMutex;
    mutable std::mutex _cameraMutex;
    mutable std::mutex _lightMutex;
    mutable std::mutex _materialMutex;
    mutable std::mutex _instancerMutex;

    // The actual contained data.
    RenderData _renderData;

    mutable std::mutex _recordingMutex;
    bool _recording = false;
    std::vector<FrameSamples> _frames;
    std::set<SdfPath> _topologyChanged;

    mutable std::mutex _timeVaryingMutex;
    std::map<SdfPath, HdDataSourceLocatorSet> _timeVaryingLocators;

    // Returns the current frame's samples; _recordingMutex must be held.
    FrameSamples &_CurrentFrame();
    void _RecordPrimvar(const SdfPath& id,
                        const TfToken& name,
                        const VtValue& value,
                        HdInterpolation interpolation);
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif // PXR_USD_IMAGING_HYDRA_PASSTHROUGH_RENDER_DATA_H
