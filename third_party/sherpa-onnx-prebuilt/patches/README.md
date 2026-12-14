# sherpa-onnx patches

Changes the SDK needs that the sherpa-onnx submodule commit does not contain yet. `build_sherpa_onnx.sh` and `build_sherpa_onnx_ios.sh` apply every `*.patch` of this folder, in file-name order, to a scratch copy of the submodule commit before they build (`prepare_sherpa_source.sh`); the submodule checkout is never modified. A patch that does not apply stops the build.

The patches are `git format-patch` output against the submodule commit `4d40f91e0ddedf4bc7937aee5a2ca5862785a745` (upstream tag `v2.0.4`); each patch applies on top of the ones before it. The build scripts also define `SHERPA_ONNX_THROW_ON_FATAL` (patch 3) and record it as `defines=` in `BUILD_INFO.txt`.

| Order | Patch | What it does | Upstream |
| --- | --- | --- | --- |
| 1 | `0001-Reject-provider-qnn-without-a-QNN-backend-library-an.patch` | rejects provider `qnn` without a QNN backend library with an error instead of starting QNN with an empty library, and checks the initialization of the QNN backend | branch `fix/qnn-validate-backend-lib` in the local sherpa-onnx checkout; no pull request yet |
| 2 | `0002-Expose-QnnConfig-in-the-C-and-C-APIs.patch` | adds `QnnConfig` (`backend_lib`, `context_binary`, `system_lib`, `htp_perf_mode`, and `decoder` for Moonshine) to the C and C++ API configs of the offline transducer, paraformer, NeMo CTC, Whisper, Moonshine, SenseVoice and Zipformer CTC recognizers and the online transducer | branch `feat/c-api-qnn-config` (commit `9ae731a`, issue #4246) in the local sherpa-onnx checkout, rebased onto the submodule commit plus patch 1; not pushed. `GetKeywordSpotterConfig` also sets the transducer `qnn_config` of the keyword spotter |
| 3 | `0003-Add-SHERPA_ONNX_THROW_ON_FATAL-to-throw-instead-of-e.patch` | with `SHERPA_ONNX_THROW_ON_FATAL` defined, `SHERPA_ONNX_EXIT` throws `std::runtime_error` instead of calling `_Exit`, so a failed QNN or model initialization can be caught; the build scripts define it for every build (`prepare_sherpa_source.sh`) | branch `feat/throw-on-fatal-macro` (commit `cb576a2e`) in the local sherpa-onnx checkout (`/Volumes/SSD/dev/sherpa-onnx`, fetched from the submodule repository of the main SDK checkout, where it was created); not pushed. It covers the `SHERPA_ONNX_EXIT` and `SHERPA_ONNX_QNN_CHECK` sites; `SHERPA_ONNX_CHECK` / `LOG(FATAL)` still `abort()` and OpenFST / kaldi fatals still `exit()` |

Delete a patch file as soon as the submodule commit contains it (the build then no longer applies it). When the submodule moves and a patch stops applying, rebase it onto the new commit and replace the file; never leave a patch that only applies with fuzz.

To regenerate a patch: check out the submodule commit in a scratch clone, cherry-pick the upstream commit (resolve conflicts with the patches before it), and run `git format-patch --no-signature -o third_party/sherpa-onnx-prebuilt/patches <submodule commit>..HEAD`.
