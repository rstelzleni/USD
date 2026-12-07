# Animation test harness (stages 0-2)

Status: frozen 2026-12-04 after user review.
Once frozen, everything marked **frozen** below is locked:
implementation agents may read it but not change it. Changes to frozen
files go through the user (see "If the harness is wrong").

This harness checks the implementation of stages 0-2 of
`docs/animation-plan.md` (usd-graphql-foundation repo). It is
deliberately independent of the implementation's internal design: it
reads render data through the existing (pre-animation) Python API, talks
to new functionality through a small adapter, and takes its expected
values from USD APIs or from a single-frame render that takes a
different code path from the one under test.

## Layout

    testenv/testHydraPassthroughAnimation.py     ctest entry point   frozen
    testenv/testHydraPassthroughAnimation/
      HARNESS.md               this file                             frozen
      genAnimationAssets.py    asset generator                       frozen
      assets/                  generated assets (committed)          frozen
      baseline/                pre-change base renders (6db79e320)   frozen
      hpanim_snapshot.py       render data -> comparable snapshots,
                               object ids, tolerances, interpolation frozen
      hpanim_oracle.py         expected values from USD APIs only    frozen
      hpanim_checks.py         the checks, stage requirements, runner frozen
      hpanim_selftest.py       H0: the harness checks itself          frozen
      hpanim_baseline.py       baseline capture tool                 frozen
      hpanim_adapter.py        implementation-facing adapter         EDITABLE

`hpanim_adapter.py` is the only file implementation agents edit. Every
change to it is called out in the stage PR. It may change *how data is
obtained*, never what is compared: no filtering, rounding, reordering or
fixing up of values. A change that alters a comparison is a frozen
change in disguise and is not allowed.

Enforcement:
- Claude Code permission deny rules on `Edit` for the frozen paths, in
  `~/Projects/usd-web/anim-experiment/.claude/settings.json`. These apply
  to sessions started in `~/Projects/usd-web/anim-experiment`, and only
  stop the Edit/Write tools, not shell commands.
- `foundation/docs/animation-experiment/check-frozen.sh` verifies a
  sha256 manifest of the frozen files (and that no files were added). The
  orchestrator runs it before every stage gate; a mismatch stops the
  stage. The manifest is written once, at freeze, after user sign-off.

### If the harness is wrong

The checks have only been exercised against today's render data (H0
plus I7 baseline); the track checks (I1, I3-I9) first meet real data in
stage 1. If an agent believes a frozen check is wrong, it stops, writes
the evidence up in the decisions log, and waits. Only the user changes a
frozen file and re-records the manifest.

## Running

    # one stage gate, through ctest (assets are copied into the run dir)
    ctest --output-on-failure -R testHydraPassthroughAnimation_stage0

    # directly, from anywhere
    python testenv/testHydraPassthroughAnimation.py --stage 0 \
        --dir testenv/testHydraPassthroughAnimation [--only a,b]

A required check with any FAIL, ERROR or NOTIMPL result fails the run.
Report-only checks never fail it.

## Stage requirements

| Check | Stage 0 | Stage 1 | Stage 2 | What it covers |
|---|---|---|---|---|
| H0 | required | required | required | harness self-test |
| I0 | required | required | required | repeated-render hygiene; stage survives render |
| I1 | | required | required | tracks applied to base == full render |
| I2 | required | required | required | USD API oracle (full renders; tracks from stage 1) |
| I3a | | required | required | expected tracks present; static has none |
| I3b | | | required | forbidden tracks absent |
| I4 | | | required | endpoints; range tiling |
| I5 | | | required | no constant-equal-to-base tracks |
| I6 | | | required | determinism, mapping hashes, weld exclusion |
| I7 | required | required | required | canonical time; baseline |
| I8 | | | required | interpolation mode consistency |
| I8report | | info | info | precision loss vs USD |
| I9 | | required | required | topology changes are warned |
| I10 | report | report | report | timings |

Extraction mode used for comparisons: welded at stages 0 and 2,
deindexed at stage 1 (the corner-to-vertex mapping for animated vertex
data is stage 2 work; deindexed order is stable at any time). I7 always
uses welded.

## External assets

Not committed (licence). Used when present, with a visible
"SKIPPED (env var not set)" line otherwise:

- `HDPT_ANIM_PIXAR_SKEL_DIR` → the `UsdSkelExamples` directory.
  Uses `HumanFemale/HumanFemale.walk.usd` and
  `HumanFemale/HumanFemale.keepAlive.usd`.
- `HDPT_ANIM_EXTRA_ASSETS` → optional colon-separated list of extra
  `.usd*` files. Empty by default; a hook for trying real-world assets.

External assets are requested at stride 1 over the first 30 frames of
their authored range (`EXTERNAL_WINDOW`) and as the two halves of that
window, and at stride 4 over the whole range. Each external asset is
checked on its own and its cached renders are freed before the next one,
which keeps HumanFemale near 28 GiB peak and ~2.5 minutes. They get
I1, I4, I5, I6, I7 (canonical time) and I10. Not I2 (the oracle's
skinning comparison only covers skeletons sharing the mesh's space) and
not I7 baseline.

In the experiment container the Pixar examples live at
`/data/pixar/UsdSkelExamples`.

## Adapter contract

    render_base(stage, refine_level, mode) -> RenderDataStruct
        base render at the canonical time, new manager
    render_frame(stage, time, refine_level, mode) -> RenderDataStruct
        full render at one time code, new manager (stage 0)
    render_animation(stage, start, end, stride, refine_level, mode)
        -> (RenderDataStruct base, list[Track])
        base render + tracks from ONE manager (stages 1-2)
    mapping_hashes(render_data) -> {hydraId: str}
        corner-to-vertex mapping / topology hash per mesh (stage 2)
    debug_counts(stage, renders, refine_level) -> list[dict]
        counters after each of `renders` renders with ONE manager, read
        through a debug-only accessor; at least 'tasks' and 'drawItems'

    mode: 'welded' | 'deindexed' (which Extract*RenderDataCopy)
    Track(hydraId, property, frames, values, interpolation)
      hydraId        the object's Hydra id as in render data
      property       harness property name (below)
      frames         sorted time codes; values: one per frame
      interpolation  'step' | 'linear'

Render data is returned as the existing `RenderDataStruct`; the frozen
snapshot code reads it, so the adapter never normalizes base data.
Track values may be any USD/Vt/Gf value; matrix-valued properties must
be `Gf.Matrix4d` (the adapter recomposes if the wire format is TRS).
Unsupported functions raise `NotImplementedError` (reported NOTIMPL).

### Properties

- mesh: `transform`, `visibility`, `points`, `normals` (authored
  `normals` or computed `smoothNormals`; unrefined meshes without
  authored normals carry none, the client computes them),
  `primvars:<name>`, `instanceTransforms`, `instanceIndices`
- camera: `transform`, `projection`, `focalLength`,
  `horizontalAperture`, `verticalAperture`, `*ApertureOffset`,
  `clippingRange`, `fStop`, `focusDistance` (Hydra units: focal length
  and apertures are tenths of a scene unit)
- light: `transform`, `visibility`, `intensity`, `exposure`, `color`,
  and the other scalar LightData fields
- material: `params:<name>` (each material param's value)

### Object ids

Hydra ids are not usable as ids: for instanced meshes they contain
generated components (`ForInstancer<hash>`, `UsdNiPropagatedPrototypes/
.../__Prototype_1/UsdNiInstancer/UsdNiPrototype/...`). The frozen
snapshot code maps each object to a USD path:

- Non-instanced objects: the authored prim path.
- Point-instancer prototype meshes: the authored path of the mesh under
  the instancer's prototype (e.g. `/World/PI/Protos/Wobbler/Plate`),
  i.e. the Hydra id with the generated components removed. Its drawn
  instances are keyed by `instanceIndices` (authored point indices).
- Meshes drawn through native instancing: the instance-proxy path
  through the instance with the lowest index (e.g.
  `/World/Widget0/Spin/Blade`). Drawn instances are keyed by their own
  instance-proxy paths, from the render data's instancer origin table.
- Native instances nested inside point-instancer prototypes: as above
  (`/World/PI/Protos/FanHolder/Fan/Spin/Blade`); drawn instances are
  compared as a multiset (Hydra reports only the innermost index).

Track hydraIds are mapped the same way, through the base render's
instancer table. The mapping must be one-to-one (a collision is an
error), and the oracle fails any id that doesn't name a prim on the
stage.

### Instanced meshes

For any mesh with an `instancerId`, the checks compare **drawn-instance
world matrices**, computed with the MeshData contract
(`world_i = transform * instanceTransforms[i]`, Gf row-vector
convention). Which property carries the animation (`transform` on the
prototype mesh, `instanceTransforms`, or both) is an implementation
choice and is not checked directly. The `instanceTransforms` and
`instanceIndices` tracks are still subject to I3 and I5.

### Interpolation

The harness interpolator (`hpanim_snapshot.evaluate`): values are held
before the first and after the last sample; `step` holds the previous
sample; `linear` lerps scalars, vectors and arrays per element, and
interpolates matrices as TRS (lerp translation and scale, slerp
rotation, shortest path). Arrays of different lengths are held, not
interpolated.

## Tolerances

- Matrices: 1e-4 absolute per element (as existing tests).
- Float vectors/scalars: 1e-5 relative, 1e-6 absolute floor.
- Integer arrays, booleans, strings: exact.
- Oracle comparisons of displayColor and points: as sets (every expected
  value has a close rendered value and vice versa), 1e-4 relative,
  because welding and deindexing duplicate and reorder vertices.

## Checks

Limitations: an asset can list check tags in `limitationChecks`; a
matching failure is reported XFAIL, an unexpected pass XPASS. Neither
fails the run.

**H0 — Harness self-test.** Interpolator unit tests (held ends, step,
linear, TRS slerp midpoint, no shrink, shortest path through 0,
translation/scale lerp, tolerances). Mutation tests: twelve deliberate
corruptions of real snapshots (transform, visibility, inherited and
faceVarying displayColor, skinned points, focalLength, light intensity,
material param, point-instance transform, dropped instance, native and
nested instance transforms) must each be detected by both the oracle
and the snapshot comparison.

**I0 — Repeated-render hygiene.** On xform_hierarchy,
native_instancing, skel_simple and vertex_anim:
- `debug_counts(stage, 50)`: every render's counters equal the first's
  (no accumulating tasks or draw items).
- After `render_base(stage)`, the caller's stage is still valid
  (regression test for the stage-expiry bug).

**I1 — Track application equals a full render.** For every asset,
request and sample time t: `apply(base, tracks, t)` equals
`render_frame(t)` for every object and property. `apply` evaluates each
track at t with the harness interpolator; properties without a track
keep their base value. Objects missing or extra on either side fail.
Meshes whose topology at t differs from the base (point count or index
count) are skipped here and handed to I9. `render_frame` is a fresh full
sync at t in a new manager: a different code path from the incremental
loop.

**I2 — USD API oracle.** `hpanim_oracle.py` never touches
HydraPassthrough. At every sample time of every request it checks full
renders (stage 0 on) and the track-applied snapshots (stage 1 on):
- mesh transform: `XformCache.GetLocalToWorldTransform`.
- point-instanced drawn instances: `ComputeInstanceTransformsAtTime`
  (excluding the prototype xform, mask ignored), then
  `ComputeMaskAtTime` and `protoIndices` to select this prototype's
  visible instances, composed as mesh-relative-to-prototype-root
  (including the root's own, possibly animated, transform) × instance ×
  instancer local-to-world.
- native drawn instances: the instance proxy's local-to-world.
- nested: the point-instancer rule applied to the instance-proxy path;
  compared as a multiset.
- visibility: `ComputeVisibility`.
- displayColor: `FindPrimvarWithInheritance(...).ComputeFlattened`.
- points (unrefined meshes only): authored points, or
  `SkinningQuery.ComputeSkinnedPoints` for skinned meshes whose
  skeleton shares the mesh's space.
- camera: transform; focalLength and apertures from `GetCamera` ×
  `Gf.Camera.FOCAL_LENGTH_UNIT` / `APERTURE_UNIT`; focusDistance.
- light: transform, intensity, color.
- material: authored UsdPreviewSurface inputs as `params:<name>`.
Attribute reads evaluate splines (including dual-valued knots) and
value clips.

**I3a — Expected tracks.** Every `expectTracks` entry has a track in the
asset's first (full-range) request. The `static` asset has no tracks in
any request.

**I3b — Forbidden tracks.** No `expectNoTracks` entry has a track in
any request.

**I4 — Endpoints and range tiling.** Every multi-sample track starts at
its request's start and ends at its end. For requests [a,b] and [c,d]
with the same stride, c = b + stride, and [a,d] also requested: the
merged tracks of the two halves, applied to the first half's base,
equal the [a,d] tracks applied to its base at every sample of [a,d] and
at every midpoint between samples. A property with a track in only one
half holds its base value at the other half's samples (dedupe dropped
it there).

**I5 — Dedupe.** No track whose values are all equal to the base value
(it should have been dropped); "equal" is each value within tolerance
of the base itself, so dropping loses at most one tolerance. Absence
of a track that should exist is caught by I1.

**I6 — Determinism and weld exclusion.**
- Two `render_base` calls (separate managers) give identical snapshots
  and identical mapping hashes.
- The base returned with every request has the same mapping hashes
  (range never affects the base).
- Meshes with `points` or `normals` tracks are not welded: welded and
  deindexed base point counts are equal.

**I7 — Canonical time and baseline.**
- Base equals `render_frame(startTimeCode)` when authored, else
  `render_frame(earliest authored time)`. (EarliestTime has no frame
  number; the earliest authored time gives the same held values.)
- Baseline: for assets whose canonical time gives the same values as
  EarliestTime (all except `canonical_late_start`), the welded base
  matches `baseline/<asset>.json`, captured from build `6db79e320`. For
  vertex-animated meshes (time-varying points/normals/non-constant
  primvars, or skinned) only their non-vertex properties are compared,
  because stage 2 deliberately stops welding them.

**I8 — Interpolation mode consistency.** For every track and every
in-between time (each skipped integer frame, and the .25/.5/.75 points
of each sample interval, for every request): the track evaluated with
its own interpolation equals the harness's ideal interpolation of the
exact full-render values at the request's sample times. The ideal mode
is `step` for visibility, instance indices, booleans and strings, and
`linear` (TRS for matrices) otherwise. This catches wrong interpolation
modes, wrong sample values, and matrices not interpolated as TRS.

**I8report — Precision loss (informational, never gating).** For every
request, the largest absolute difference between each track evaluated
at the in-between times and `render_frame` at those times. This is the
precision the time-sampled tracks lose against USD (spline curvature,
jumps between frames, dual-valued knots, eased motion). It depends on
the data, not the implementation, so nothing fails on it; it answers
"how much do clients lose" at the end of the work. The
`limitationChecks` tags in `rotation_past_360` and
`spline_discontinuity` predate this decision and are unused.

**I9 — Topology changes are warned.** Every object skipped by I1 for a
topology change must be named in a warning containing "topology"
(captured from stderr during `render_animation`), at most once per
render. `topology_change` must trigger this.

**I10 — Timings (report only).** Base, per-request animation, and
total full-render time per asset. Records the incremental-loop speedup
and the cost of the HumanFemale assets.

## Asset cases

Generated by `genAnimationAssets.py`; each file carries its own
`animTest` metadata (description, requests, expected/forbidden tracks,
render settings, limitations).

| Asset | Exercises |
|---|---|
| static | zero tracks; baseline identity |
| canonical_default_and_samples | default + samples; samples win at startTimeCode |
| canonical_late_start | startTimeCode after first sample (preroll) |
| canonical_no_start | no range authored → EarliestTime |
| xform_hierarchy | inherited animation; static sibling gets nothing |
| rotation_past_360 | past-360 and eased reverse to -720 (replaces example.usda) |
| sparse_samples | sparse/fractional samples, out-of-range and subframe requests |
| constant_in_range | dedupe rule both ways |
| visibility | mesh and inherited visibility, step |
| primvars_displayColor | 4 interpolations through the vertex mapping |
| hierarchical_primvars_visibility | inherited displayColor (with an override); nested visibility; static-invisible child |
| camera | transform + focalLength; static focusDistance |
| lights | intensity/color/transform; static light |
| material | params:diffuseColor; static roughness |
| point_instancer | animated positions/orientations |
| point_instancer_invisibleIds | varying instance count (open question) |
| point_instancer_nested | animation inside a PI prototype; animated native instance nested in a PI prototype |
| native_instancing | prototype-internal + per-instance animation |
| vertex_anim | points tracks; welding exclusion |
| subdiv_vertex_anim | refined points and normals per frame (refineLevel 1) |
| topology_change | warn + hold |
| splines | bezier/held/linear+loop; flat spline dedupes |
| spline_discontinuity | dual-valued knots; subframes either side of the jump |
| value_clips | clip-driven animation across a clip switch |
| skel_simple | CPU-skinned points (committed skel stand-in) |
| HumanFemale walk / keepAlive (external) | real-world skel at scale |

`point_instancer_invisibleIds`: if the implementation can't support a
varying instance count, it must warn; the checks keep failing until the
user moves the asset to a documented limitation. Agents may not.

## Decisions (answered 2026-12-04)

1. Object ids: USD paths as described in "Object ids".
2. `debug_counts` (I0) may use a debug-only C++ accessor.
3. I8 split: required I8 checks interpolation against ideal
   interpolation of exact samples; the difference from USD is reported
   by I8report only. Linear vs spline differences are known and not
   tested.
4. I10 is report-only. Revisit if performance turns out fragile.
5. Redundant skel coverage (`skel_simple` alongside HumanFemale) is
   wanted; more cases may be added as they come up.
6. `example.usda` dropped; its coverage is folded into
   `rotation_past_360`.

Storm is not a usable reference (its values can't be extracted, which
is why hydraPassthrough exists). Matching the USD API oracle (I2) is
the accepted definition of correct.

