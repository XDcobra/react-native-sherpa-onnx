# sherpa-onnx patches

Changes the SDK needs that the sherpa-onnx submodule commit does not contain yet. `build_sherpa_onnx.sh` and `build_sherpa_onnx_ios.sh` apply every `*.patch` of this folder, in file-name order, to a scratch copy of the submodule commit before they build (`prepare_sherpa_source.sh`); the submodule checkout is never modified. A patch that does not apply stops the build.

The patches are `git format-patch` output against the submodule commit `4d40f91e0ddedf4bc7937aee5a2ca5862785a745` (upstream tag `v2.0.4`).

| Order | Patch | What it does | Upstream |
| --- | --- | --- | --- |
| 1 | `0001-Reject-provider-qnn-without-a-QNN-backend-library-an.patch` | rejects provider `qnn` without a QNN backend library with an error instead of starting QNN with an empty library, and checks the initialization of the QNN backend | branch `fix/qnn-validate-backend-lib` in the local sherpa-onnx checkout; no pull request yet |

Delete a patch file as soon as the submodule commit contains it (the build then no longer applies it). When the submodule moves and a patch stops applying, rebase it onto the new commit and replace the file; never leave a patch that only applies with fuzz.

To regenerate a patch: check out the submodule commit in a scratch clone, cherry-pick the upstream commit (resolve conflicts with the patches before it), and run `git format-patch --no-signature -o third_party/sherpa-onnx-prebuilt/patches <submodule commit>..HEAD`.
