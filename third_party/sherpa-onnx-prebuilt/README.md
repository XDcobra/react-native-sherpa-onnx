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

### Using built `.so` in the React Native SDK

Prefer letting **Gradle** resolve prebuilts (`android/prebuilt-download.gradle`: local `jniLibs`, Maven `com.xdcobra.sherpa:sherpa-onnx`, or GitHub `ANDROID_RELEASE_TAG`). If you need a fully local layout after `./build_sherpa_onnx.sh`, copy `android/<abi>/lib/*.so` into `android/src/main/jniLibs/<abi>/` in the RN package (same paths the Gradle task would populate). Then build with `-PsherpaOnnxLocalNative=true` (or `SHERPA_ONNX_LOCAL_NATIVE=1`) so Gradle keeps your files instead of resolving the release again; see `docs/internal/PREBUILT_RESOLUTION.md`.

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
- Built stripped `.so` files under `android/<abi>/lib/` can be copied into the RN module’s `android/src/main/jniLibs/<abi>/` when not using Maven/GitHub fetch.
