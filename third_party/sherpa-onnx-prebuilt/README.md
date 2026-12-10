# sherpa-onnx Android prebuilts

This folder contains scripts to build sherpa-onnx native libraries for Android and copy them into the SDK. The resulting `.so` files are used by the React Native Android build.

**ONNX Runtime source:** The build **always** uses this repo’s GitHub Release (tag `ort-android-qnn-v*`, see `third_party/onnxruntime_prebuilt/VERSIONS`) when available. That release is built by `.github/workflows/build-onnxruntime-android-release.yml`. If the release is missing or the download fails, the script falls back to sherpa-onnx’s default (onnxruntime-libs). So the SDK is no longer tied to the stock onnxruntime from sherpa-onnx once the ORT+QNN release exists.

## Building (Linux / macOS)

**Requirements:** Android NDK (set one of `ANDROID_NDK`, `ANDROID_NDK_HOME`, or `ANDROID_NDK_ROOT`). For the default **Kotlin API** build, **Android SDK** is also required (set `ANDROID_HOME` or `ANDROID_SDK_ROOT`) so that `android.jar` is available when compiling the Kotlin API.

The build runs in a scratch copy of the submodule commit with the files of [`patches/`](patches/README.md) applied on top (`SHERPA_ONNX_WORK_DIR`, default `build_android_work/` or `build_ios_work/` here); the submodule checkout itself is never modified, and a patch that does not apply stops the build. `SHERPA_ONNX_SOURCE_DIR` names another sherpa-onnx checkout instead of the submodule.

Initialize the sherpa-onnx submodule if needed:

```sh
git submodule update --init third_party/sherpa-onnx
```

### Without QNN (default)

Builds all ABIs (arm64-v8a, armeabi-v7a, x86, x86_64) **without** Qualcomm NPU support. No extra SDK required.

```sh
cd third_party/sherpa-onnx-prebuilt
./build_sherpa_onnx.sh
```

### With QNN (Qualcomm NPU) for arm64-v8a

To enable QNN acceleration on supported Snapdragon devices:

1. Download and install the [Qualcomm QNN SDK](https://qpm.qualcomm.com/) and set `QNN_SDK_ROOT` to its installation directory.
2. Run the build with the `--qnn` flag:

```sh
export QNN_SDK_ROOT=/path/to/qnn-sdk
cd third_party/sherpa-onnx-prebuilt
./build_sherpa_onnx.sh --qnn
```

If `QNN_SDK_ROOT` is not set or invalid, the script exits with a clear error before running CMake. See [sherpa-onnx QNN build docs](https://k2-fsa.github.io/sherpa/onnx/qnn/build.html) for details.

### Using the build in the React Native SDK

Nothing to copy. While `LOCAL_PREBUILTS_REQUIRED` (next to this README) exists, the SDK links only the prebuilts of these scripts and never the release in `ANDROID_RELEASE_TAG` / `IOS_RELEASE_TAG`: Gradle reads `android/<abi>/lib`, `android/include` and `android/BUILD_INFO.txt` from here, `pod install` installs `sherpa_onnx.xcframework` from here, and both fail with the build command when the output is missing or was built from another sherpa-onnx commit than the one the SDK records (`git rev-parse HEAD:third_party/sherpa-onnx`). Rebuild after every submodule or patch change. The scripts record the commit and the applied patches in `BUILD_INFO.txt` next to the outputs.

When the maintainer has published sherpa-onnx prebuilts built from the recorded submodule commit with the patches of patches/, the marker file is deleted and the SDK resolves the release again; see `docs/internal/PREBUILT_RESOLUTION.md`.

## iOS

`./build_sherpa_onnx_ios.sh` builds the same submodule commit with the same patches into `sherpa_onnx.xcframework` (static ONNX Runtime of `third_party/onnxruntime_prebuilt/VERSIONS`, Core ML and XNNPACK included). The `GIT_REF` argument the CI workflow passes is ignored.

## API variant: Kotlin vs Java (for Maven classifiers)

The build script can produce JVM API jars used when packaging **fat** AARs. React Native consumes the **native-only** Maven default and does not need these jars.

- `./build_sherpa_onnx.sh` — Kotlin API → `android/java/classes.jar`.
- `./build_sherpa_onnx.sh --java` — Java API only → `android/java/classes.jar`.
- `./build_sherpa_onnx.sh --both` — Kotlin → `classes.jar`, Java → `classes-java.jar` (release workflow uses `--both`).

**Maven layout (from 2.0.1-2):** same version; distinguish by classifier via `create_sherpa_onnx_aar.sh` modes `native` | `kotlin` | `java`:

- Native / default: `com.xdcobra.sherpa:sherpa-onnx:VERSION@aar` (jni + c-api; no Kotlin/Java API).
- Kotlin: `com.xdcobra.sherpa:sherpa-onnx:VERSION:kotlin@aar` (fat AAR).
- Java: `com.xdcobra.sherpa:sherpa-onnx:VERSION:java@aar` (fat AAR).

**Breaking:** before 2.0.1-2 the default AAR was the Kotlin API. Kotlin consumers must switch to `:kotlin@aar`.

## Output layout

- `android/<abi>/lib/*.so` – **stripped** libraries for runtime (e.g. `libsherpa-onnx-jni.so`). Used in `sherpa-onnx-android.zip` / Maven AAR.
- `android-native-debug-symbols/<abi>/*.so` – **unstripped** copies (same BuildID) for Crashlytics / Play Console. Packaged only as GitHub Release asset `sherpa-onnx-android-native-debug-symbols.zip` — **not** on Maven, **not** for app runtime.
- `android/java/classes.jar` – sherpa-onnx API (default: Kotlin from `sherpa-onnx/kotlin-api`; or Java from `sherpa-onnx/java-api` when using `--java`). With `--both`, `classes-java.jar` is also produced.
- `android/BUILD_INFO.txt` – sherpa-onnx commit, ONNX Runtime version, applied patches (name + sha256); checked by Gradle.
