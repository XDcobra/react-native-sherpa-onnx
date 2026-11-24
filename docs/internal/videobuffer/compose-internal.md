# GPU compositor core (`video/compose`) — internal notes

The compositor draws every picture the user sees: export frames, the preview, stills and timeline thumbnails. This folder holds its shared C++ core: the scene model, the `SceneBuilder`, the colour and blend model, the `GpuDevice` interface, the renderer and the shaders. The GLES 3.0 (Android) and Metal (iOS, macOS host) backends implement `GpuDevice`.

Roadmap and status: [media-editing-extensions.md](../../future-work/media-editing-extensions.md), row G.

**Status:** the core, the renderer and both backends exist and pass the golden tests on Metal and GLES. Nothing in the SDK drives them yet: today's export and preview still use the CPU path (`VideoExportSession`, `OverlayCompositor`) until G3 to G6 move them over.

## Pipeline

```mermaid
flowchart LR
  plan["ExportPlan + output time"] --> builder["SceneBuilder<br/>(Composition)"]
  builder --> scene["Scene<br/>canvas + draws"]
  dec["Decoded frame<br/>(leased)"] --> bind["FrameBinding"]
  scene --> render["Renderer"]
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
| `Renderer.{h,cpp}` | `Scene` → input passes → canvas pass → `to_output`, over `GpuDevice` only |
| `ShaderPrograms.h` | Which generated vertex / fragment stage each `ShaderProgram` uses |
| `HalfFloat.h` | Half ↔ float (RGBA16F readback, LUT uploads) |
| `shaders/` | The GLSL 4.50 sources, `external/` (hand-written GLES input stage), `generated/` |
| `platform/android/GlesGpuDevice.{h,cpp}` | The GLES 3.0 backend (EGL context, pbuffer) |
| `ios/videobuffer/compose/MetalGpuDevice.{h,mm}` | The Metal backend (iOS and the macOS host) |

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

Plane textures are R8 / RG8, or R16 / RG16 for 10-bit (Metal, or GLES with `EXT_texture_norm16`). Without norm16 (the emulator), the same 16-bit samples go into R16UI / RG16UI textures. `yuv_to_rgb_uint` reads them with `texelFetch` and filters the chroma itself, because integer textures do not filter. Both variants see the same sample values (integer / 65535), so the uniforms are the same.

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

`generated/layout.txt` lists every block, member offset and texture binding from the SPIR-V reflection. `ShaderSources.h` carries the same per stage as a table (`ShaderBinding`): GLSL ES 3.00 has no binding qualifiers, so the GLES backend assigns them by name after linking.

**Draw position.** `draw.frag` computes the box-local position of each fragment from `gl_FragCoord`, by inverting the box transform, as the CPU reference does. It does not use an interpolated varying: rasterisers snap vertices to a subpixel grid, and on a rotated quad an interpolated position follows the snapped corners. On the emulator's software renderer that put a 30° draw up to 1/30 px off, 13.7 codes at 10-bit. `DrawUniforms.target.w` says whether `gl_FragCoord.y` runs bottom-up, which is the case for a GLES window surface.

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

## Renderer

`Renderer::Render(scene, frames, canvas)` records, and never submits:
1. **Input passes.** There is one per distinct decoded frame. The renderer gets the frame from `frames(draw)`, a `FrameBinding`. Planes go through `yuv_to_rgb` (`yuv_to_rgb_uint` for integer planes), an OES texture through the external stage. The output is an RGB intermediate at the source's size, in the canvas format. A 10-bit source on an RGBA8 canvas keeps RGBA16F where that is renderable. Intermediates are pooled across frames; the pool drops a size or format that a frame did not use.
2. **The canvas pass.** It clears to the premultiplied background, then runs every draw with the `draw` program, blended `ONE, ONE_MINUS_SRC_ALPHA`.

`ToOutputPlanes` writes Y (R8 / R16) and CbCr (RG8 / RG16, half size) in the output's matrix, range, bit depth and siting. `ToOutputRgba` writes RGBA with an optional compensation matrix. Pipelines are cached by program, target format and blend.

These fail instead of drawing something else:
- a video draw without a frame;
- a blur background (E23);
- a text draw without a texture (E26);
- a canvas target of the wrong size.

The caller submits the work and holds the frame leases in `InFlightFrames` with the fence.

## Backends

**The `DrawQuad` contract.** Both backends implement it the same way:
- **Geometry:** a 4-vertex triangle strip with no vertex buffers.
- **Binding 0** (`PassUniforms`): written by the backend from the pass's target.
- **Binding 1:** the command's uniform block, for both stages.
- **Bindings 2 and up:** `textures[i]` goes to binding 2 + i. A slot the program declares but the command leaves 0 gets a dummy of the declared type (2D, 3D or integer). The LUT of a draw without one is the common case.
- **Sampler state per binding:** clamp to edge on every axis; linear without mipmaps for filterable formats, nearest for integer formats and the LUT (which `texelFetch` reads).
- **No other state:** no depth, stencil, scissor, culling or dithering.
- **Uploads** are refused inside a pass.
- **Fences** grow with every `Submit`.
- **Readbacks** complete with the next submission's fence. `ReadPixels` returns `VIDEO_TRY_AGAIN` until that fence completes.

**Y orientation.** Row 0 is the top row everywhere. GLES render-to-texture puts NDC y = −1 at row 0, so `GpuCaps::renderTargetFlipY` is true there and the vertex stages flip (`target.z = −1`). Uploads, sampling and `glReadPixels` then need no flip. Metal needs none at all.

**GLES 3.0** (`GlesGpuDevice`):
- **Context:** one EGL context per device (shareable with a given context), plus a 1×1 pbuffer, or no surface with `EGL_KHR_surfaceless_context`. All calls come from one thread; the context is made current when another one was.
- **No ES 3:** without an ES 3 config, context or driver version, `Create` fails with `VIDEO_GPU_UNAVAILABLE`.
- **Probes:** `EXT_color_buffer_half_float` / `_float` (confirmed by a framebuffer completeness check), `EXT_texture_norm16`, `EXT_YUV_target`, `OES_EGL_image_external_essl3`, the maximum texture size.
- **Textures** have immutable storage. Uploads use `UNPACK_ROW_LENGTH` for strides.
- **Uniforms:** one buffer per binding, orphaned per draw.
- **Fences** are `glFenceSync` + `glFlush`.
- **Readback** goes through a pixel pack buffer, mapped once its fence completed. It reads RGBA / `UNSIGNED_BYTE` for 8-bit targets, `UNSIGNED_INT_2_10_10_10_REV` for RGB10_A2, half float or float for RGBA16F, `UNSIGNED_SHORT` for norm16 and `RGBA_INTEGER` for integer targets, then repacks to the target format.
- **External images:** `ImportExternal` binds an `EGLImageKHR` to a `GL_TEXTURE_EXTERNAL_OES` texture. With a null image it creates a bare OES texture for a SurfaceTexture to attach to (G3; `GlName` hands out its name).
- **The external stage** is the hand-written `external_to_rgb.es.frag`, either driver-converted with an undo matrix or with `GL_EXT_YUV_target`. G2 binds it with an identity undo; G3 adds the probed driver matrix.

**Metal** (`MetalGpuDevice`):
- **Setup:** the system default device, one command queue and a `CVMetalTextureCache`. No device gives `VIDEO_GPU_UNAVAILABLE`.
- **Pipelines** come from the generated MSL, compiled at runtime with strict IEEE maths.
- **Textures** are private. Uploads are staged through a blit in the command stream, so they stay ordered with the draws.
- **Submissions:** a `Submit` commits the command buffer, and its completion handler completes the fence.
- **Readback** is a blit into a shared buffer.
- **External images:** `ImportExternal` takes a `CVPixelBufferRef` plane (R8 / RG8, R16 / RG16 for x420, BGRA as RGBA8). The size comes from the buffer; non-planar buffers report 0 for the plane size. Every command buffer that samples or renders into such a texture retains its `CVMetalTexture` until it completes. The texture can be a render target, which G4 uses for encoder pools.

**Android build.** The library compiles `compose/` and `GlesGpuDevice` and links `GLESv3`. The preview's `EglWindowGl` (the FFmpeg display path) now opens an ES 3 context. It falls back to ES 2 where the driver has no ES 3 config, so that legacy path keeps working on every device. Its shaders are ESSL 1.00, which both versions run.

## CPU reference and host tests

`test/cpp/compose/reference_renderer.{h,cpp}` evaluates the shaders on the CPU in double precision: `yuv_to_rgb`, the `draw` blend, `to_output`. The backend golden tests compare GPU readbacks against it. `fake_gpu_device.h` is a recording `GpuDevice` that checks handle lifetimes.

| Test file | What |
| --- | --- |
| `compose_color_math_test` | Curves, BT.2408 levels, gamut matrices, colour bars, x420, chroma siting, EETF, LUT against published values |
| `compose_color_stage_test` | Identity rules, gamut conversion, graphics white on HDR, unsupported cases, export output colour |
| `compose_scene_builder_test` | Segments, seams inside frames, sub-frame pieces, blanks, rotation, mirror, `maxSide`, overlay windows, the frame rule |
| `compose_reference_test` | Chroma weights, premultiplied blend order, masks, border, opacity; rotated scenes equal libyuv's rotation pixel for pixel |
| `compose_gpu_device_test` | Format selection, frame lifetime against the fake device |
| `compose_shader_contract_test` | Uniform layout, shared constants, source table and binding convention, uniform packing |
| `compose_renderer_test` | Renderer pass structure against the fake device: one input pass per frame, cached pipelines, pooled intermediates, the integer-plane program, failures |
| `compose_export_parity_test` (in `videobuffer_demux_host_test`) | `SceneBuilder` against the real export, frame for frame |

## GPU golden tests

The same suite (`test/cpp/compose/golden/compose_golden_test.cpp`) runs on both backends:
- **Metal:** `compose_metal_golden_test` in `ctest` on the macOS host. Its main file adds the `CVPixelBuffer` imports.
- **Metal in the iOS simulator:** `scripts/compose/run_metal_goldens_ios_sim.sh` builds the same binary for the simulator and runs it with `simctl spawn` in the booted simulator.
- **GLES:** an Android executable, run with `scripts/compose/run_gles_goldens.sh <serial>`. The script builds it with the NDK for the device's ABI, pushes it to `/data/local/tmp`, runs it, and removes it again. It needs no app and no Metro, and it refuses to run on a locked device. On a device with norm16 it runs a second time with `GOLDEN_NO_NORM16=1`, so both 10-bit plane paths run. It records the probed capabilities in `caps.txt`. The GLES main file adds the external stage on an `EGLImage` and the `EglWindowGl` present-and-hand-over check.

Every case renders known planes or images as a `Scene`, reads it back and compares it with the CPU reference. The reference models the pipeline as built: the intermediate and the canvas are rounded to their texture formats after every pass.

**Cases:**
- NV12 and P010 in BT.601 / 709 / 2020, limited and full range, with norm16 and integer planes;
- the draw blend: premultiplied images; rect, rounded and circle masks with anti-aliasing; border; opacity; rotation and mirror inside the box;
- through the real `SceneBuilder`: rotation 0 / 90 / 180 / 270 with mirror, `maxSide`, an E3 overlay and a blank;
- `to_output` Y / CbCr planes at 8-bit (BT.709, BT.601 full, BT.2020) and 10-bit, and RGBA;
- RGBA16F and RGB10_A2 canvases;
- a non-identity colour stage (SDR video and graphics on PQ BT.2020);
- readback fences, and row 0 on top.

**Tolerances:**
- **8-bit targets:** 1 code; PSNR ≥ 48 dB.
- **10-bit targets:** 1 code (10-bit); PSNR ≥ 58 dB.
- **Draws that resample onto a 10-bit target:** 2 codes. Apple GPUs resolve bilinear filtering in fixed point, which shows on a few dozen high-contrast samples. No rounding of the reference weights reproduces it, so it is a bound, not a model.

Blur has no golden yet: the CPU reference has no blur, and P6 adds both.

