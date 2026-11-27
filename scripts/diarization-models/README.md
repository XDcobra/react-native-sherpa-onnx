# diarization model release assets

This folder contains a CSV-driven pipeline that builds one `.tar.bz2` archive per model ID and uploads missing archives to the GitHub release tag `diarization-models`.

For **Nemotron-3** Sortformer export / quant / CPU parity (Parse-style HF card),
see [`nemotron-3/README.md`](nemotron-3/README.md). Hub packs live at
[XDcobra/Nemotron-3-Diarization-ONNX](https://huggingface.co/XDcobra/Nemotron-3-Diarization-ONNX);
`sources.csv` ships FP32 + FP16 + INT8 as separate release archives
(FP16/INT8 include `model.onnx_data`; FP32 is a single embedded graph).

Release page:
https://github.com/XDcobra/react-native-sherpa-onnx/releases/tag/diarization-models

## CSV format

File: `scripts/diarization-models/sources.csv`

- Delimiter: semicolon (`;`)
- Required header columns: `id;onnx_url;license;license_type;commercial_use`
- Optional columns (any order after the required set): `metadata`, `onnx_data_url`

Columns:

| Column | Required | Description |
| --- | --- | --- |
| `id` | yes | Directory name inside archive and archive base name (`<id>.tar.bz2`) |
| `onnx_url` | yes | Direct URL to the ONNX model file (saved as `<id>/model.onnx`) |
| `license` | no | Optional URL for license text; downloaded as `<id>/LICENSE`; also written to `license_url` in `diarization-models-license-status.csv` |
| `license_type` | yes | SPDX/license label (e.g. `nvidia-open-model-license`, `openmdw-1.1`) for app license screens |
| `commercial_use` | yes | `yes`, `no`, or `unknown`, same convention as other `*-models-license-status.csv` files |
| `metadata` | no | Optional URL or relative path to model metadata JSON (e.g. `metadata/<id>.json`); copied as `<id>/metadata.json`. If omitted, automatically checks `scripts/diarization-models/metadata/<id>.json`. |
| `onnx_data_url` | no | Optional URL for ONNX external data; saved as `<id>/model.onnx_data` next to the graph (required for Nemotron FP16/INT8 Hub packs). |

Example rows:

```text
diar_streaming_sortformer_4spk-v2.1;https://huggingface.co/…/diar_streaming_sortformer_4spk-v2.1.onnx;https://huggingface.co/…/LICENSE;nvidia-open-model-license;yes;metadata/diar_streaming_sortformer_4spk-v2.1.json;
diar_streaming_nemotron3_sortformer_8spk;https://huggingface.co/…/onnx/fp32/model.onnx;https://huggingface.co/…/LICENSE;openmdw-1.1;yes;metadata/diar_streaming_nemotron3_sortformer_8spk.json;
diar_streaming_nemotron3_sortformer_8spk-fp16;https://huggingface.co/…/onnx/fp16/model.onnx;https://huggingface.co/…/LICENSE;openmdw-1.1;yes;metadata/diar_streaming_nemotron3_sortformer_8spk-fp16.json;https://huggingface.co/…/onnx/fp16/model.onnx_data
```

### `checksum.txt`

After each non–dry-run publish, the script refreshes release asset **`checksum.txt`**: one line per `<id>.tar.bz2`, **tab** between filename and **SHA-256** (hex), same style as [k2-fsa/sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) and `alignment-models` release checksums. Existing hashes are reused when archives were not rebuilt; missing hashes are filled from local files or by downloading the asset from the release.

### Diarization license CSV sync (CI)

The workflow **Publish diarization model assets** runs `sync_diarization_license_status.js` (unless `--dry-run`), which merges rows into:

- `android/src/main/assets/model_licenses/diarization-models-license-status.csv`
- `ios/Resources/model_licenses/diarization-models-license-status.csv`

Columns: `asset_name`, `license_type`, `commercial_use`, `confidence` (`high`), `detection_source` (`manual`), `license_url` (from the `license` column); `obligations`, `creator`, `source_url` and `converted_by` stay empty and are derived by the SDK. The job commits and pushes when those files change.

## Archive layout

Each generated archive contains exactly one model directory:

```text
<id>/
  model.onnx
  model.onnx_data  # only if onnx_data_url is set (external weights)
  LICENSE          # only if license column is non-empty
  metadata.json    # streaming parameters, chunk sizes, and model contract
```

## Script usage

Build archives only (no release API call, no upload):

```bash
node scripts/diarization-models/build_and_upload.js --dry-run
```

Build and upload missing archives to the default release:

```bash
GITHUB_TOKEN=... node scripts/diarization-models/build_and_upload.js
```

### Download authentication

- **GitHub URLs** (`github.com`, `raw.githubusercontent.com`, `objects.githubusercontent.com`, `codeload.github.com`, etc.): if `GITHUB_TOKEN` or `GH_TOKEN` is set, it is sent as `Authorization: Bearer …` on downloads.
- **Hugging Face URLs** (`huggingface.co`, `*.huggingface.co`, `hf.co`): in CI set **`HUGGINGFACE_TOKEN`** for `Authorization: Bearer …` on downloads (recommended for LFS / anonymous rate limits).

Useful flags:

- `--csv <path>`: Override CSV source path
- `--repo <owner/name>`: Override target repository
- `--tag <release-tag>`: Override release tag (default: `diarization-models`)
- `--build-dir <path>`: Override local build directory (default: `build/diarization-models`)
- `--dist-dir <path>`: Override archive output directory (default: `dist/diarization-models`)
- `--dry-run`: Build only, skip release lookup and uploads

## Requirements

- Node.js 18+
- `tar` CLI
- `gh` CLI only for upload mode
- `GITHUB_TOKEN` or `GH_TOKEN` for release lookup/upload and for authenticated GitHub downloads
- `HUGGINGFACE_TOKEN` (optional) for Hugging Face downloads in CI
