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

**sherpa-onnx while `LOCAL_PREBUILTS_REQUIRED` exists:** stages 3 to 5 are not used for it, see the section below the table. **Optional skips:** FFmpeg and libarchive are skipped entirely when `sherpaOnnxDisableFfmpeg` or `sherpaOnnxDisableLibarchive` is set in `gradle.properties`; see [disable-ffmpeg.md](../disable-ffmpeg.md) and [disable-libarchive.md](../disable-libarchive.md).

**sherpa-onnx: local patched prebuilts only (until the maintainer publishes).** The SDK needs the sherpa-onnx the build scripts produce: the submodule commit (`third_party/sherpa-onnx`) with the patch files of `third_party/sherpa-onnx-prebuilt/patches/` applied (see its `README.md`). The release prebuilts that `ANDROID_RELEASE_TAG` / `IOS_RELEASE_TAG` name predate those patches, so while the marker file `third_party/sherpa-onnx-prebuilt/LOCAL_PREBUILTS_REQUIRED` exists, sherpa-onnx is never taken from Maven or GitHub on either platform. The tag files stay as they are. The marker is tracked and shipped in the package; the build outputs are git-ignored.

**QNN versions (split).** The sherpa-onnx QNN support is compiled against the QAIRT 2.40.0.251030 headers named in `third_party/sherpa-onnx-prebuilt/QNN_HEADERS` (upstream's header archive, downloaded and checked by `build_sherpa_onnx.sh --qnn`; `BUILD_INFO.txt` records `qairt=`). The ONNX Runtime QNN execution provider stays at `QNN_SDK_VERSION` of `third_party/onnxruntime_prebuilt/VERSIONS` (2.43.1) until its prebuilt is rebuilt with the next release; `ANDROID_RELEASE_TAG` of the ONNX Runtime prebuilt is not touched. Every sherpa-onnx build defines `SHERPA_ONNX_THROW_ON_FATAL` (`defines=` in `BUILD_INFO.txt`).

Build them once per submodule commit or patch change:

- Android (all ABIs; `--qnn` adds QNN for arm64-v8a): `cd third_party/sherpa-onnx-prebuilt && ./build_sherpa_onnx.sh`. Put the `.github/scripts/android-cmake-shared-stl.sh` shim first on `PATH`; the script fails when the libraries do not use the shared libc++ or lack the NNAPI path, and it ignores `SHERPA_ONNX_ONNXRUNTIME_ROOT`.
- iOS: `cd third_party/sherpa-onnx-prebuilt && ./build_sherpa_onnx_ios.sh` (the `GIT_REF` argument of the CI workflow is accepted and ignored; the submodule commit is built). It links the ONNX Runtime version of `third_party/onnxruntime_prebuilt/VERSIONS`, the same one the Android build links; `SHERPA_ONNX_ONNXRUNTIME_VERSION` overrides it.

Both scripts build in a scratch copy of the commit the SDK records (`git rev-parse HEAD:third_party/sherpa-onnx`; `SHERPA_ONNX_WORK_DIR` names the copy, the submodule checkout is never modified), fail when the submodule is at another commit, apply every patch there and stop when one does not apply. Next to the outputs they write `BUILD_INFO.txt` (`sherpa_onnx_commit=`, the ONNX Runtime version, and the name and sha256 of every applied patch).

| Platform | Output the build reads | Check |
|----------|------------------------|-------|
| Android | `third_party/sherpa-onnx-prebuilt/android/<abi>/lib/*.so` (`jni/<abi>/` also works), `android/include/sherpa-onnx/c-api/*.h`, `android/BUILD_INFO.txt`; `downloadNativeLibsIfNeeded` copies them into `src/main/jniLibs` and `src/main/cpp/include/sherpa-onnx` and stamps the result (`build/prebuilt-downloads/sherpa-onnx-version.txt` = the BUILD_INFO content, so `clean` only repeats the copy) | The build fails with the build command when a library, the headers or `BUILD_INFO.txt` is missing, or when `BUILD_INFO.txt` records another `sherpa_onnx_commit` than the SDK records, other patches than the files of `patches/` (name + sha256), or no `defines=SHERPA_ONNX_THROW_ON_FATAL`. There is no Maven or GitHub fallback for sherpa-onnx; the other packages resolve as usual. |
| iOS | `third_party/sherpa-onnx-prebuilt/sherpa_onnx.xcframework` (with `BUILD_INFO.txt` inside); `scripts/setup-ios-framework.sh`, run by `pod install` through the podspec, installs it into `ios/Frameworks/sherpa_onnx.xcframework` when that differs | `pod install` aborts with the build command when the framework or its `BUILD_INFO.txt` is missing, names another commit, other patches or no `defines=SHERPA_ONNX_THROW_ON_FATAL`. No stamp file is used; a leftover `.framework-version-sherpa-onnx` is removed. |

Without git (a package copy without `.git`) the commit comparison is skipped; the build outputs are still required.

**Flipping back to release prebuilts.** When the maintainer has published sherpa-onnx prebuilts built from the recorded submodule commit with the patches of patches/ (the build scripts and workflows above produce them; set `ANDROID_RELEASE_TAG` / `IOS_RELEASE_TAG` to the published tags in the same change), delete `third_party/sherpa-onnx-prebuilt/LOCAL_PREBUILTS_REQUIRED`. Stages 1 to 4 of the table above then apply to sherpa-onnx again, `setup-ios-framework.sh` downloads the tagged framework, and the local outputs are only used as stage 1 when no stamp matches. The patch files are deleted when the submodule commit contains them.

**FFmpeg video-SW variant:** Gradle `sherpaOnnxEnableVideoSwDecoders=true` skips stage 1 (`third_party/ffmpeg_prebuilt/android` is the audio-only pin) and selects Maven `com.xdcobra.sherpa:ffmpeg-vsw:<ver>@aar` or GitHub `ffmpeg-vsw-android-v<ver>` / `ffmpeg-vsw-android.zip` (tag file `ANDROID_VSW_RELEASE_TAG`). iOS uses `IOS_VSW_RELEASE_TAG` → `ffmpeg-vsw-ios-framework.zip` when `SHERPA_ONNX_ENABLE_VIDEO_SW_DECODERS=1`. Publish via **Prebuilt - FFmpeg video-SW (Android) Release** and **Framework - FFmpeg video-SW (iOS) Release**. Default `ffmpeg` stays audio-only. The download stamp is `<ver>-vsw` so flipping the flag re-resolves. Runtime still uses `avcodec_find_decoder`. See [codecs.md](../codecs.md).

**Opt-in (default off):**

- **libwebp** resolves only when `sherpaOnnxEnableLibwebp=true`. Otherwise download/link is skipped and WebP decode/export rejects with `ERR_IMAGE_WEBP_DISABLED`. See [imagebuffer-offline.md](../imagebuffer-offline.md) and `third_party/libwebp_prebuilt/README.md`.
- **PDFium** resolves only when `sherpaOnnxEnablePdfium=true`. Otherwise download/link is skipped and `extractPdfTextLayer` rejects with `ERR_PDF_PDFIUM_DISABLED`. See [pdf-offline.md](../pdf-offline.md) and `third_party/pdfium_prebuilt/README.md`.

## Artifact matrix

For each row, resolution tries **1 --> 2 --> 3 --> 4** in order; **5** applies if nothing satisfied the requirement.

| Package | Part | Contents / notes | `third_party` layout (stage 1) | Stage 2 (module) | Stage 3 (Maven) | Stage 4 (GitHub asset) |
|---------|------|------------------|-------------------------------|------------------|-----------------|-------------------------|
| **sherpa-onnx** | JNI | `libsherpa-onnx-jni.so`, `libsherpa-onnx-c-api.so`, `libsherpa-onnx-cxx-api.so` per ABI (**no** `libonnxruntime.so`; use ONNX Runtime AAR) | `third_party/sherpa-onnx-prebuilt/android/<abi>/lib/*.so` or `jni/<abi>/*.so` (the only source while `LOCAL_PREBUILTS_REQUIRED` exists) | `src/main/jniLibs/<abi>/` | `sherpaOnnxAar` --> `jni/<abi>/` | `sherpa-onnx-android.zip` --> `<abi>/**` |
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

## Host build for the C++ host tests

The sherpa-dependent host tests (`test/cpp`) link a macOS/Linux build of the same sherpa-onnx commit and patches: `third_party/sherpa-onnx-prebuilt/build_sherpa_onnx_host.sh <out-dir>` writes `<out-dir>/lib` and the patched headers `<out-dir>/include` (the tests put them before the submodule's headers) with the same `BUILD_INFO.txt` record (plus `platform=host` and `onnxruntime=<version>`). Pass `<out-dir>/lib` as `SHERPA_ONNX_HOST_LIBDIR`; without it these tests are not built. `test/cpp/cmake/verify_sherpa_host_lib.cmake` checks the headers exist and the record (submodule checkout and commit, patch sha256s, ONNX Runtime version) at configure time and on every `ctest` run (fixture `sherpa_host_lib_verify`); the test executables compare version, git sha1 and git date of the loaded library with `version.cc`.
