# GPU compositor core (`video/compose`) — internal notes

The compositor draws every picture the user sees: export frames, the preview, stills and timeline thumbnails. This folder holds its shared C++ core: the scene model, the `SceneBuilder`, the colour and blend model, the `GpuDevice` interface and the shaders. The GLES 3.0 (Android) and Metal (iOS) backends implement `GpuDevice` on top of it.

Roadmap and status: [media-editing-extensions.md](../../future-work/media-editing-extensions.md), row G.

**Status:** the core is host-only so far. No backend renders it yet, and today's export still uses the CPU path (`VideoExportSession`, `OverlayCompositor`).

## Pipeline

```mermaid
flowchart LR
  plan["ExportPlan + output time"] --> builder["SceneBuilder<br/>(Composition)"]
  builder --> scene["Scene<br/>canvas + draws"]
  dec["Decoded frame<br/>(leased)"] --> bind["FrameBinding"]
  scene --> render["Renderer (G2)"]
  bind --> render
  render --> input["Input stage<br/>yuv_to_rgb / external"]
  input --> draw["draw<br/>colour stage + blend"]
  draw --> canvas[("Canvas<br/>RGBA8 / RGBA16F / RGB10_A2")]
  canvas --> out["to_output<br/>Y + CbCr or RGBA"]
  out --> enc["Encoder / display / readback"]
```

## Files

| File | What |
| --- | --- |
| `Scene.h` | The model of one output frame: canvas, background, ordered draws, `FrameBinding` |
| `SceneBuilder.{h,cpp}` | `Composition`: export plan + time → `OutputFrame` → `Scene`; the plan-timing rules |
| `ColorMath.{h,cpp}` | Reference colour math (transfer curves, gamut, YUV ↔ RGB, chroma siting, BT.2390 EETF, tetrahedral LUT) |
| `ColorStage.{h,cpp}` | Source and output colour descriptions, the per-draw colour stage, its CPU evaluation |
| `GpuDevice.h` | The backend interface: textures, render targets, pipelines, quad draws, fences, readback |
| `FrameLifetime.h` | `InFlightFrames`: decoder leases held until their submission's fence completes |
| `CanvasFormat.{h,cpp}` | Canvas and plane texture formats from the probed capabilities |
| `ShaderUniforms.{h,cpp}` | The std140 uniform blocks as C++ structs, and their packing |
| `shaders/` | The GLSL 4.50 sources, `external/` (hand-written GLES input stage), `generated/` |

## Scene model

A `Scene` is one output frame:
- the **canvas**: its size and a background (a colour, or a blurred source for E23);
- the **draws**, back to front. Each draw has:
  - a **source** (`SourceRef`): video frame, image or text; its texture; its full `SourceColor` (primaries, transfer, matrix, range, bit depth, plane layout, chroma siting, log curve);
  - a **source rect** (crop) in source pixels;
  - a **destination transform**: centre, width and clockwise rotation. The height follows the source rect's aspect, unless it is set explicitly. A mirror flips the box in its own frame, before the rotation;
  - a **mask** (none, rect, rounded, circle; anti-aliased edges), a **border** and an **opacity**;
  - a **colour stage** descriptor;
  - a **z** (layer order) and the input layer it came from.

Coordinates are canvas pixels with the origin at the top-left. Pixel (x, y) has its centre at (x + 0.5, y + 0.5). Row 0 of every image is its top row. A backend whose texture origin is bottom-left (GLES render-to-texture) flips once in its vertex stage (`target.z = -1`), so the model never does.

A video draw names its frame (`frameIndex`, `framePtsUs`), and the renderer binds the decoded frame at render time (`FrameBinding`). The binding carries the frame's own matrix and range, which can differ from the track's after a decoder fallback.

**Room for later features.** The model already expresses these; the builder rejects them as "not supported yet" until their phase:

| Feature | In the model |
| --- | --- |
| E23 canvas | `CanvasSpec` (size, colour or blur background), `PieceLook` (fit, crop), `BackgroundKind::Blur` with its source, rect and transform |
| E24 layers | `CompositionInput::sources` (further videos and stills, `VideoSourceInfo::image`); `PieceLook::sourceIndex` (a source per main-track piece); `LayerInput` (source, timing, box, crop, mask, border, opacity, z); draws sorted by `z`; `sourceIndex` per draw |
| E25 colour | `ColorOps` (tone map, Log decode, 3D LUT with strength, input space and domain); `SourceColor::log`; HDR output transfers |
| E26 text | `DrawKind::Text` with a `TextRun`; `TextInput` |

## SceneBuilder

`Composition::Prepare` snaps the plan to whole frames, exactly as the export does:
- A source piece keeps the frames whose midpoint lies in its range. A piece shorter than a frame keeps the frame covering its start.
- A blank becomes whole frames on the output fps grid.
- The pieces are laid out from 0 again.

Then:
- `FrameAt(k)` gives output frame k;
- `FrameNear(t)` gives the frame shown at time t;
- `SceneFor` / `SceneAt` build its scene.

**One frame rule.** A time shows the first output frame whose midpoint is at or after it. This is `Timeline::FirstSampleAtOrAfterMid` applied to the output frames. Within a piece the source frames' own midpoints decide, so a seam inside a frame switches to the next piece and never shows a source frame outside the piece.

**Not switched yet.** `IterateRequest` fps / strideUs sampling and `DecodeSession::Acquire` still pick the covering frame (`Timeline::SampleAtPts`). They move to this rule when stills and the preview render through the compositor (G5 / G6).

**Parity with today's export:**
- segments in any order (repeated, backwards);
- blanks (black in the output range);
- rotation and mirror (rotate, then mirror the upright picture, as libyuv does);
- `maxSide` (the even output size; the video draw fills it exactly);
- E3 overlays (visible for `from <= pts < to` on the output timeline, blanks included, later entries on top).

Overlay rectangles are exact fractions of the canvas. The CPU path's even snap came from NV12 chroma pairs; the GPU path blends in RGB, so it does not need the snap.

The plan-timing helpers repeat the export's private ones. `compose_export_parity_test` runs the real export and checks every frame against the builder: count, pts, source frame or blank, overlay visibility and size. G5 deletes the export's copies.

## Colour and blend model

**Per-draw colour stage, before blending:**
1. Decode the source transfer to linear display light (cd/m² / 10000).
2. Apply the colour operations (E25).
3. Convert the gamut to the output primaries.
4. Encode with the output transfer: BT.709 for SDR, HLG or PQ for keep-HDR.

**Blending** happens on the encoded values in the output space: premultiplied source-over, `dst = src + (1 - src.a) * dst`. Per fragment, the draw:
1. samples the source;
2. unpremultiplies it;
3. runs the colour stage;
4. premultiplies again;
5. paints the border over the content;
6. multiplies by the mask coverage and the opacity.

**The identity case.** SDR on SDR of one gamut class with no operations is the identity, so the encoded values pass through as the CPU export did. BT.601, BT.709 and unspecified primaries are one class, and the BT.709, BT.601 and sRGB curves are one family.

**SDR graphics on HDR output.** Images, text and solid colours sit at BT.2408 graphics white, 203 cd/m²: PQ 0.58, HLG 0.75. SDR video is decoded with BT.1886, sRGB graphics with the sRGB curve.

**What fails instead.** Anything not implemented yet fails with `VIDEO_INVALID_ARGUMENT` and never falls back to a silent identity:
- HDR to SDR tone mapping;
- Log decoding;
- LUTs;
- other transfers;
- unknown primaries.

The BT.2390 EETF and the tetrahedral LUT already exist as reference math and in `colour.glsl`, for P9.

**Export output colour at parity.** `OutputColorForExport` keeps the source's primaries, transfer and matrix in the range the decoder delivered. Its tag is `ExportColorDescription`. So the stage of every video draw is the identity.

**Canvas format:**
- RGBA8 for 8-bit output;
- for 10-bit output, RGBA16F where it is renderable (Metal; ES 3.2; ES 3.0 with `EXT_color_buffer_half_float` / `_float`), else RGB10_A2.

Plane textures are R8 / RG8, or R16 / RG16 for 10-bit (Metal, or GLES with `EXT_texture_norm16`). Without norm16, a 10-bit upload fails; G3 adds the fallback.

**Input and output stages:**
- `yuv_to_rgb` reads planes as `code = sample · scale`. That is 255 for 8-bit, 65535/64 for MSB-aligned 10-bit (x420, P010) and 65535 for LSB-aligned uploads.
- It applies the range levels: 16 / 219 / 128 / 224, scaled by the bit depth, or the full span.
- Chroma siting is an offset in chroma texels: left (the H.264 / HEVC default) is (+0.25, 0).
- `to_output` writes Y per pixel. Each chroma texel is the mean of four bilinear taps around the luma position it is sited at: for left siting, [1 2 1] / 4 around column 2j, over rows 2k and 2k + 1.
- With a Surface or pool where the codec converts RGB, `to_output` writes RGBA. Its matrix pre-compensates a probed codec matrix (G4).

## Frame lifetime

A decoded frame is leased from its decode session and imported (`GpuDevice::ImportExternal`) or uploaded, then bound to the draws that show it. After `Submit`, the renderer hands the lease and the imported texture to `InFlightFrames` together with the fence. Both are released only once that fence completes. With N frames in flight, a decode session on this path needs N buffers beyond its own look-ahead. A SurfaceTexture holds one image at a time, so its next frame is rendered only after the previous lease was released.

## Shaders

There is one GLSL 4.50 source per stage under `compose/shaders/`. `colour.glsl` (curves, OOTF, gamut, tetrahedral LUT, `applyColourStage`) and the uniform blocks are includes.

| Program | Source | Use |
| --- | --- | --- |
| `fullscreen.vert` | | Quad over the target for every full-target pass |
| `yuv_to_rgb.frag` | planes | Input stage → RGB in the source's encoding |
| `external/external_to_rgb.es.frag` | hand-written ESSL 3.00 | Input stage for a SurfaceTexture: driver matrix undone, or `GL_EXT_YUV_target` |
| `draw.vert` / `draw.frag` | | One draw |
| `colour.frag` | | The colour stage alone (stage tests, LUT previews) |
| `blur.frag` | | Separable Gaussian pass (E23; first version) |
| `to_output.frag` (`PLANE_Y` / `PLANE_UV` / `PLANE_RGBA`) | | Canvas → encoder or display format |

**Bindings:**
- 0: `PassUniforms` (the full-target vertex stage);
- 1: the program's block;
- 2 and up: its textures.

`generated/layout.txt` lists every block, member offset and texture binding from the SPIR-V reflection.

**Build.** `scripts/shaders/build.sh` does the following:
1. compiles each source with glslang to SPIR-V (Vulkan 1.0 rules);
2. cross-compiles it with SPIRV-Cross to GLSL ES 3.00 (all highp; each output validated with glslang) and MSL 2.1;
3. writes `generated/gles/*`, `generated/msl/*`, `generated/ShaderSources.h` (every source as a string literal), `layout.txt` and `MANIFEST`.

The outputs are checked in, so app builds need no shader tools. The tools are pinned in `scripts/shaders/tools.sh` and recorded in `MANIFEST`. Edit a source, run the script, and commit the sources and `generated/` together.

**Checks (ctest):**
- `compose_shaders_current` (`scripts/shaders/check.sh`):
  - always: the inputs hash and the outputs hash in `MANIFEST` match. That catches stale outputs and hand-edited generated files;
  - with the pinned tools installed: a fresh build is identical to the checked-in files.
- `compose_host_test`:
  - the C++ uniform structs against `layout.txt`;
  - the `CURVE_*` and `MASK_*` constants against the C++ enums;
  - the generated source table.
- `compose_msl_host_test` (macOS): the generated MSL compiles with the system Metal compiler.

## CPU reference and host tests

`test/cpp/compose/reference_renderer.{h,cpp}` evaluates the shaders on the CPU in double precision: `yuv_to_rgb`, the `draw` blend, `to_output`. The backend golden tests compare GPU readbacks against it. `fake_gpu_device.h` is a recording `GpuDevice` that checks handle lifetimes.

| Test file | What |
| --- | --- |
| `compose_color_math_test` | Curves, BT.2408 levels, gamut matrices, colour bars, x420, chroma siting, EETF, LUT against published values |
| `compose_color_stage_test` | Identity rules, gamut conversion, graphics white on HDR, unsupported cases, export output colour |
| `compose_scene_builder_test` | Segments, seams inside frames, sub-frame pieces, blanks, rotation, mirror, `maxSide`, overlay windows, the frame rule |
| `compose_reference_test` | Chroma weights, premultiplied blend order, masks, border, opacity; rotated scenes equal libyuv's rotation pixel for pixel |
| `compose_gpu_device_test` | Format selection, frame lifetime against the fake device |
| `compose_shader_contract_test` | Uniform layout, shared constants, source table, uniform packing |
| `compose_export_parity_test` (in `videobuffer_demux_host_test`) | `SceneBuilder` against the real export, frame for frame |
