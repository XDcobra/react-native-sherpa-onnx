# Android prebuilt resolution

Every externally supplied Android artifact (native `.so`, C headers, `classes.jar`) is resolved through a unified priority cascade implemented in `android/prebuilt-download.gradle`.

## Priority stages

| Stage | Label | Meaning |
|------:|-------|---------|
| **1** | `THIRD_PARTY` | Prebuilt files committed under `third_party/<bundle>/android/` — no network required. Requires both JNI libs and headers to be complete; partial trees fall through to stage 3. |
| **2** | `LOCAL_SDK` | Already present under the Android library module (`android/src/main/jniLibs/<abi>/`, `android/src/main/cpp/include/…`) with a matching version stamp under `android/build/prebuilt-downloads/*-version.txt`. |
| **3** | `MAVEN_AAR` | Gradle configurations: `sherpaOnnxAar`, `ffmpegAar`, `libarchiveAar`, `lexborAar`, `libyuvAar`, `libwebpAar` (opt-in), `pdfiumAar` (opt-in), `onnxruntimeAar` (e.g. `com.xdcobra.sherpa:*`). |
| **4** | `GITHUB_RELEASE` | `curl` from `https://github.com/<repo>/releases/download/<tag>/<asset>.zip`. The tag is read from `third_party/*/ANDROID_RELEASE_TAG`. |
| **5** | `ERROR` | `RuntimeException` / failed build when a required artifact is still missing after all applicable stages. |

**Optional skips:** FFmpeg and libarchive are skipped entirely when `sherpaOnnxDisableFfmpeg` or `sherpaOnnxDisableLibarchive` is set in `gradle.properties`; see [disable-ffmpeg.md](../disable-ffmpeg.md) and [disable-libarchive.md](../disable-libarchive.md).

**Local sherpa-onnx override:** the stamp under `android/build/prebuilt-downloads/` is removed by `clean`, and without it stage 2 does not apply, so a locally built sherpa-onnx / onnxruntime copied into `src/main/jniLibs` and `src/main/cpp/include` would be replaced from the release. Set the Gradle property `sherpaOnnxLocalNative=true` (for example `-PsherpaOnnxLocalNative=true` or in `~/.gradle/gradle.properties`) or the environment variable `SHERPA_ONNX_LOCAL_NATIVE=1` to keep those files as they are. The sherpa-onnx and onnxruntime parts then skip stages 1, 3 and 4, log `LOCAL_OVERRIDE` and write no stamp. Missing sherpa-onnx files fail the build with a message instead of being downloaded. Other packages (FFmpeg, libarchive and so on) resolve as usual. Unset the property to return to the pinned release. `sherpaOnnxLocalNative` needs the headers and the libraries of one build: `build_sherpa_onnx.sh` writes the matching `c-api.h` and `cxx-api.h` to `android/include/sherpa-onnx/c-api/` next to the libraries, and copying only the libraries over headers of another version gives a different config struct layout (a null recognizer at best, memory corruption at worst). The script also fails when the output does not use the shared libc++ (put the `.github/scripts/android-cmake-shared-stl.sh` shim on `PATH` first), ignores `SHERPA_ONNX_ONNXRUNTIME_ROOT` and clears each ABI's `install/` before building.

**sherpa-onnx build facts:** the provider pre-check needs to know what the linked sherpa-onnx can do (`android/src/main/cpp/ort/SherpaBuildFacts.h`). By default the SDK derives it from the prebuilt version (`ANDROID_RELEASE_TAG` / `IOS_RELEASE_TAG`, or `SHERPA_ONNX_VERSION`). A locally built AAR or xcframework (a patch applied, a branch not yet released) must say what it carries:

| Fact | Meaning | Derived from the version |
| --- | --- | --- |
| `nnapi_runtime_check` | sherpa-onnx checks the Android API level at run time, so `nnapi` can attach in its engines | 2.0.4 and later |
| `coreml_options` | sherpa-onnx engines apply the keys of `coreml:<file>` | 2.0.4 and later |
| `nnapi_xnnpack_options` | sherpa-onnx engines apply the keys of `nnapi:<file>` and `xnnpack:<file>` | never (set it explicitly) |
| `qnn` | sherpa-onnx is built with QNN | Android arm64-v8a release prebuilts |
| `qnn_engine_config` | the sherpa-onnx C API forwards a QNN configuration (backend library, context binary); without it `qnn` is `not_compiled` in sherpa engines, because they would start QNN with an empty backend library and crash | never (set it explicitly) |

Set `nnapi_runtime_check` for a locally built AAR only after `strings libsherpa-onnx-c-api.so | grep -x 'Use nnapi'` succeeds: the SDK cannot see sherpa-onnx's own fallback to cpu, so a build without the NNAPI path and with this fact would report `nnapi` as created while running cpu. `build_sherpa_onnx.sh` checks the strings of every ABI (`.github/scripts/verify-android-nnapi.sh`) and fails when `nnapi_provider_factory.h` cannot be staged; `--no-nnapi` turns both checks off.

Android: Gradle property `sherpaOnnxBuildFacts` (for example `-PsherpaOnnxBuildFacts=nnapi_runtime_check,qnn`) or the environment variable `SHERPA_ONNX_BUILD_FACTS`. iOS: the environment variable `SHERPA_ONNX_BUILD_FACTS` when running `pod install` (for example `SHERPA_ONNX_BUILD_FACTS=coreml_options pod install`). The list replaces the derived facts completely; `none` turns every fact off. An unknown name fails the build. Use it together with `sherpaOnnxLocalNative` (Android) for a locally built AAR.

**FFmpeg video-SW variant:** Gradle `sherpaOnnxEnableVideoSwDecoders=true` skips stage 1 (`third_party/ffmpeg_prebuilt/android` is the audio-only pin) and selects Maven `com.xdcobra.sherpa:ffmpeg-vsw:<ver>@aar` or GitHub `ffmpeg-vsw-android-v<ver>` / `ffmpeg-vsw-android.zip` (tag file `ANDROID_VSW_RELEASE_TAG`). iOS uses `IOS_VSW_RELEASE_TAG` → `ffmpeg-vsw-ios-framework.zip` when `SHERPA_ONNX_ENABLE_VIDEO_SW_DECODERS=1`. Publish via **Prebuilt - FFmpeg video-SW (Android) Release** and **Framework - FFmpeg video-SW (iOS) Release**. Default `ffmpeg` stays audio-only. The download stamp is `<ver>-vsw` so flipping the flag re-resolves. Runtime still uses `avcodec_find_decoder`. See [codecs.md](../codecs.md).

**Opt-in (default off):**

- **libwebp** resolves only when `sherpaOnnxEnableLibwebp=true`. Otherwise download/link is skipped and WebP decode/export rejects with `ERR_IMAGE_WEBP_DISABLED`. See [imagebuffer-offline.md](../imagebuffer-offline.md) and `third_party/libwebp_prebuilt/README.md`.
- **PDFium** resolves only when `sherpaOnnxEnablePdfium=true`. Otherwise download/link is skipped and `extractPdfTextLayer` rejects with `ERR_PDF_PDFIUM_DISABLED`. See [pdf-offline.md](../pdf-offline.md) and `third_party/pdfium_prebuilt/README.md`.

## Artifact matrix

For each row, resolution tries **1 --> 2 --> 3 --> 4** in order; **5** applies if nothing satisfied the requirement.

| Package | Part | Contents / notes | `third_party` layout (stage 1) | Stage 2 (module) | Stage 3 (Maven) | Stage 4 (GitHub asset) |
|---------|------|------------------|-------------------------------|------------------|-----------------|-------------------------|
| **sherpa-onnx** | JNI | `libsherpa-onnx-jni.so`, `libsherpa-onnx-c-api.so`, `libsherpa-onnx-cxx-api.so` per ABI (**no** `libonnxruntime.so`; use ONNX Runtime AAR) | `third_party/sherpa-onnx-prebuilt/android/jni/<abi>/*.so` | `src/main/jniLibs/<abi>/` | `sherpaOnnxAar` --> `jni/<abi>/` | `sherpa-onnx-android.zip` --> `<abi>/**` |
| **sherpa-onnx** | Native debug symbols | Unstripped `libsherpa-onnx-*.so` per ABI (Crashlytics / Play). **Not** app runtime. | `android-native-debug-symbols/<abi>/` (local build output only) | — | — | `sherpa-onnx-android-native-debug-symbols.zip` (**GitHub Release only**; no Maven) |
| **sherpa-onnx** | C headers | `c-api/**` (e.g. `c-api.h`) | `third_party/sherpa-onnx-prebuilt/android/include/sherpa-onnx/c-api/**` | `src/main/cpp/include/sherpa-onnx/` | AAR `c-api/**` | ZIP `c-api/**` |
| **sherpa-onnx** | Java/Kotlin API | **Not used by RN SDK** (C/CXX only). From 2.0.1-2: default Maven AAR is native-only; external apps use classifiers `:kotlin@aar` / `:java@aar`. Zip may still ship `java/classes.jar` for non-SDK consumers. | — | — | — | — |
| **FFmpeg** | JNI | `libavcodec.so`, `libavformat.so`, `libavutil.so`, `libswresample.so`, `libavfilter.so`, `libshine.so` | `third_party/ffmpeg_prebuilt/android/jni/<abi>/` | `src/main/jniLibs/<abi>/` | `ffmpegAar` | `ffmpeg-android.zip` |
| **FFmpeg** | C headers | `libavcodec/avcodec.h` etc. | `third_party/ffmpeg_prebuilt/android/include/**` | `src/main/cpp/include/ffmpeg/` | AAR `include/**` | ZIP `include/**` |
| **FFmpeg vsw** (opt-in) | JNI + headers | same `.so` set; H.264/HEVC SW decoders inside `libavcodec` | — (stage 1 skipped; audio-only pin is not vsw) | stamp `<ver>-vsw` in `ffmpeg-version.txt` | `ffmpeg-vsw` AAR | `ffmpeg-vsw-android-v<ver>` / `ffmpeg-vsw-android.zip` |
| **libarchive** | JNI | `libarchive.so`, `libzstd.so` | `third_party/libarchive_prebuilt/android/jni/<abi>/` | `src/main/jniLibs/<abi>/` | `libarchiveAar` | `libarchive-android.zip` |
| **libarchive** | C headers | `archive.h` | `third_party/libarchive_prebuilt/android/include/**` | `src/main/cpp/include/libarchive/` | AAR `include/**` | ZIP `include/**` |
| **lexbor** | JNI | `liblexbor.so` | `third_party/lexbor_prebuilt/android/jni/<abi>/` (or `<abi>/lib/`) | `src/main/jniLibs/<abi>/` | `lexborAar` | `lexbor-android.zip` |
| **lexbor** | C headers | `lexbor/html/parser.h` | `third_party/lexbor_prebuilt/android/include/**` | `src/main/cpp/include/lexbor/` | AAR `include/**` | ZIP `include/**` |
| **libyuv** | JNI | `libyuv.so` | `third_party/libyuv_prebuilt/android/jni/<abi>/` (or `<abi>/lib/`) | `src/main/jniLibs/<abi>/` | `libyuvAar` | `libyuv-android.zip` |
| **libyuv** | C headers | `libyuv/convert.h` | `third_party/libyuv_prebuilt/android/include/**` | `src/main/cpp/include/libyuv/` | AAR `include/**` | ZIP `include/**` |
| **libwebp** | JNI | `libwebp.so`, `libsharpyuv.so` | `third_party/libwebp_prebuilt/android/jni/<abi>/` (or `<abi>/lib/`) | `src/main/jniLibs/<abi>/` | `libwebpAar` | `libwebp-android.zip` |
| **libwebp** | C headers | `webp/decode.h` | `third_party/libwebp_prebuilt/android/include/**` | `src/main/cpp/include/webp/` | AAR `include/**` | ZIP `include/**` |
| **pdfium** (opt-in) | JNI | `libpdfium.so` | `third_party/pdfium_prebuilt/android/jni/<abi>/` | `src/main/jniLibs/<abi>/` | `pdfiumAar` | `pdfium-android.zip` |
| **pdfium** (opt-in) | C headers | `fpdfview.h` etc. | `third_party/pdfium_prebuilt/android/include/**` | `src/main/cpp/include/pdfium/` | AAR `include/**` | ZIP `include/**` |
| **ONNX Runtime** | core `.so` | **`libonnxruntime.so`** (AAR or full `third_party`). The SDK uses the C/C++ API only; there is no ONNX Runtime Java API. | `third_party/onnxruntime_prebuilt/android/jni/<abi>/` | `src/main/jniLibs/<abi>/` | `onnxruntimeAar` → copy per ABI | — |
| **ONNX Runtime** | C/C++ headers | `include/**` inside the published AAR (for native consumers) | — | — | `onnxruntimeAar` (optional extract) | — |

**ORT release tag / Maven version:** `third_party/onnxruntime_prebuilt/ANDROID_RELEASE_TAG` uses `ort-android-qnn-v<version>` where `<version>` is the Maven coordinate suffix, e.g. `1.24.4-qnn2.43.1.260218-1` (trailing `-N` is an **ORT build number** for rebuilds at the same ORT+QNN pin). `android/prebuilt-versions.gradle` strips the prefix and uses the remainder as `ortVersion`.

## Gradle tasks

| Task | Responsibility |
|------|---------------|
| `downloadNativeLibsIfNeeded` | JNI `.so`, C headers, and version stamps for all packages (sherpa-onnx, FFmpeg, libarchive, lexbor, libyuv, libwebp, pdfium when enabled, ORT as applicable). Runs stages 1-->2-->3-->4 per package. |
| `checkJniLibs` | Hard-fails if any required `.so` is missing after `downloadNativeLibsIfNeeded`. Depends on it. |

**Versions** are defined in `android/prebuilt-versions.gradle`; AAR configurations in `android/build.gradle`.
