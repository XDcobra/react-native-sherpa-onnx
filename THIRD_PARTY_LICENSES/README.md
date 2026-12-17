# Third-party license texts

This directory contains **full license texts** for libraries shipped with this module (e.g. sherpa-onnx, ONNX Runtime, FFmpeg, libyuv). See the repository [README](../README.md#third-party-libraries) for links.

VideoBuffer uses [libyuv](libyuv.txt) (BSD-3-Clause; Google `PATENTS` grant in the `third_party/libyuv` submodule). Consumer prebuilts come from `third_party/libyuv_prebuilt`.

FFmpeg VP9 software encode uses [libvpx](libvpx.txt) (BSD-3-Clause + WebM `PATENTS` grant; submodule `third_party/libvpx`, pin `v1.17.0`). Prebuilts come from `third_party/libvpx_prebuilt` and are linked into the FFmpeg Android/iOS releases. FFmpeg’s native `vp9` decoder is LGPL and does not require libvpx.

The audio mixer (`react-native-sherpa-onnx/audiomix`) time-stretches clips with [signalsmith-stretch](signalsmith.txt) (MIT) and its FFT library signalsmith-linear (MIT). Both are header-only and vendored unmodified in `android/src/main/cpp/vendor/signalsmith` (versions in `VERSION.txt` there).

ImageBuffer WebP decode and export use [libwebp](libwebp.txt) (BSD-3-Clause + WebM `PATENTS` grant; submodule `third_party/libwebp`, pin `v1.6.0`). Consumer prebuilts come from `third_party/libwebp_prebuilt`. Linking is opt-in (`sherpaOnnxEnableLibwebp` / `SHERPA_ONNX_ENABLE_LIBWEBP`).

Alignment romanization uses rule data derived from [uroman](uroman.txt). The file starts with upstream `LICENSE.txt` (MIT-style permission notice; upstream https://github.com/isi-nlp/uroman). The SDK notice `src/alignment/romanization/uroman/NOTICE.md` follows after a separator.

Some model packs use the NVIDIA Open Model License. The text is [nvidia_omla.txt](nvidia_omla.txt). Per-model rows live in the licence CSVs (`nvidia-open-model-license`).

PDF (`react-native-sherpa-onnx/pdf`) uses opt-in PDFium. [pdfium/pdfium.txt](pdfium/pdfium.txt) is the PDFium licence (BSD-3-Clause, with Apache-2.0 parts). The other files in [pdfium/](pdfium/) are licences of components statically linked into `libpdfium`, plus the MIT licence of the pdfium-binaries build scripts. Prebuilts come from `third_party/pdfium_prebuilt`.

OCR (PP-OCR spike / `PpocrBackend`) additionally attributes RapidOCR and PaddleOCR under Apache-2.0 — see [`rapidocr-paddleocr.txt`](rapidocr-paddleocr.txt).

E-documents (`react-native-sherpa-onnx/document`) use [pugixml](pugixml.txt) (MIT; submodule `third_party/pugixml`, compiled into `sherpaonnx`) and [lexbor](lexbor.txt) (Apache-2.0; submodule `third_party/lexbor`, consumer prebuilts via `third_party/lexbor_prebuilt`). MOBI/KF8 decompress and record layout follow algorithms documented in [foliate-js `mobi.js`](https://github.com/johnfactotum/foliate-js/blob/main/mobi.js) (MIT; [foliate-js.txt](foliate-js.txt)). The SDK ships its own C++ port, not that JavaScript file.

## Prebuilt model release assets (per-model metadata)

**Model-specific license data** (which release asset has which `license_type`, what it permits, who made it) is **not** stored here. It is maintained as CSV and **bundled with the native library**, so apps can read it without extra Metro assets. Read it with `getModelLicenses()` from `react-native-sherpa-onnx/licenses` (see [docs/model-licenses.md](../docs/model-licenses.md)).

| Platform | Path (in this repo) |
|----------|---------------------|
| **Android** | [`android/src/main/assets/model_licenses/`](../android/src/main/assets/model_licenses/) |
| **iOS** | [`ios/Resources/model_licenses/`](../ios/Resources/model_licenses/) |

Both folders hold byte-identical copies of these files:

| File | Models |
|------|--------|
| `asr-models-license-status.csv` | ASR / STT release models |
| `qnn-asr-models-license-status.csv` | QNN ASR binaries |
| `tts-models-license-status.csv` | TTS |
| `punctuation-models-license-status.csv` | Punctuation |
| `alignment-models-license-status.csv` | Forced alignment |
| `speech-enhancement-models-license-status.csv` | Speech enhancement |
| `source-separation-models-license-status.csv` | Source separation |
| `speaker-recongition-models-license-status.csv` | Speaker embedding (file name spelling is historic) |
| `speaker-segmentation-models-license-status.csv` | Speaker segmentation |
| `diarization-models-license-status.csv` | Diarization |
| `kws-models-license-status.csv` | Keyword spotting |
| `audio-tagging-models-license-status.csv` | Audio tagging |
| `ocr-models-license-status.csv` | OCR |

### Columns

`asset_name,license_type,commercial_use,obligations,creator,source_url,license_url,converted_by,confidence,detection_source`

| Column | Meaning |
|--------|---------|
| `asset_name` | Release asset (file or archive name). |
| `license_type` | Licence id, see the table below. |
| `commercial_use` | `yes`, `no` or `unknown`: the licence permits commercial use when its obligations are met. |
| `obligations` | Optional override, separated by a vertical bar (`attribution`, `license_notice`, `share_alike`, `copyleft`, `use_restrictions`); `none` for an empty list. Empty = derived from `license_type`. |
| `creator`, `source_url`, `converted_by` | Optional overrides for the credit. Empty = derived from the asset name and `license_url`; unknown families stay empty. |
| `license_url` | Where the licence was verified (model card, licence file or dataset page). |
| `confidence` | `high`, `medium` or `low`. |
| `detection_source` | How the row was found: `manual`, `huggingface_model_card`, `modelscope_detail_json`, `archive_license_file`, `scan_exhausted`. |

Values with commas are not allowed in a cell (percent-encode them). A `manual` row is never re-scanned or overwritten by `scripts/ci/update_model_license_csv.sh`; clear `manual` to let automation run again. When a licence is not documented by its author, the row says `unknown` instead of a guess.

### License types, commercial use and obligations

`obligations` come from `license_type` unless the row overrides them (table: `src/licensing/terms.ts`).

| License type | `commercial_use` | Obligations | Reference |
| :--- | :--- | :--- | :--- |
| apache-2.0 | `yes` | license_notice | [Apache 2.0](https://opensource.org/license/apache-2-0/) |
| bsd-2-clause, isc, zlib | `yes` | license_notice | [OSI licences](https://opensource.org/licenses) |
| mit | `yes` | license_notice | [MIT](https://opensource.org/license/mit/) |
| bsd-3-clause | `yes` | license_notice | [BSD 3-Clause](https://opensource.org/license/bsd-3-clause/) |
| unlicense, public-domain | `yes` | none | [Unlicense](https://unlicense.org/) |
| cc0, cc0-1.0 | `yes` | none | [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/) |
| cc-by, cc-by-3.0, cc-by-4.0 | `yes` | attribution | [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) |
| cc-by-sa, cc-by-sa-3.0-es, cc-by-sa-4.0 | `yes` | attribution, share_alike | [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/) |
| gpl, gpl-2.0, gpl-3.0, lgpl, lgpl-2.1, lgpl-3.0, agpl-3.0 | `yes` | license_notice, copyleft | [GNU licences](https://www.gnu.org/licenses/) |
| mpl-2.0 | `yes` | license_notice, copyleft | [MPL 2.0](https://www.mozilla.org/MPL/2.0/) |
| nvidia-open-model-license | `yes` | attribution, license_notice, use_restrictions | [NVIDIA Open Model License](https://www.nvidia.com/en-us/agreements/enterprise-software/nvidia-open-model-license/) |
| funasr-model-license-1.1 | `yes` | attribution, use_restrictions | [FunASR Model Open Source License 1.1](https://github.com/modelscope/FunASR/blob/main/MODEL_LICENSE) |
| openmdw-1.1 | `yes` | license_notice | [OpenMDW 1.1](https://openmdw.ai/) |
| openrail-m | `yes` | license_notice, use_restrictions | [OpenRAIL-M](https://www.licenses.ai/ai-licenses) |
| cc-by-nc, cc-by-nc-4.0, cc-by-nc-nd-4.0, cc-by-nc-sa, cc-by-nc-sa-4.0 | `no` | none | [CC BY-NC 4.0](https://creativecommons.org/licenses/by-nc/4.0/) |
| custom-non-commercial, custom-research-only, research-only | `no` | none | N/A |
| ngc-terms-of-use | `no` | none | [NVIDIA NGC terms](https://ngc.nvidia.com/legal/terms) |
| no-license | `no` | none | No licence granted: all rights reserved. |
| proprietary-restricted | `no` | none | Closed or custom licence with restrictions. |
| unknown, exhausted, See URL | `unknown` | none | Not determined (`exhausted`: scan found no licence). |

Obligations:

- **attribution**: credit the creator (name, source, licence).
- **license_notice**: ship the licence text and copyright notice with the model.
- **share_alike**: adaptations must use the same licence.
- **copyleft**: strong copyleft (GPL family); source disclosure duties apply.
- **use_restrictions**: the licence limits some uses (field-of-use or behavioural terms); read it.

`funasr-model-license-1.1` grants use, copy, modify and share. You must name the source, the author and the model names. The licence ends if you denigrate the models in public (conduct clause), the models come without warranty, and the terms may be revised upstream. The SenseVoice maintainers confirm commercial use of the official weights is allowed when the licence is followed.

`custom-non-commercial` also covers the Moonshine Community License of the non-English Moonshine models. It allows research and non-commercial use, and commercial use only after registering with Moonshine AI and below US$1,000,000 annual revenue; the SDK treats this as `no`.

### QNN packs

QNN binary packs come from the upstream tags `asr-models-qnn-binary`, `-2` and `-3` (GitHub allows at most 1000 assets per release, so upstream continues in a numbered tag). All three are listed by the download manager and licensed in `qnn-asr-models-license-status.csv`. Each pack takes the licence of its base model family, so every variant (SoC, window length, int8) of a family has the same row values.

**A new continuation tag needs a stream entry** in `scripts/ci/sherpa_asr_model_release_streams.json` (same `license_csv`), an extra tag in `src/download/paths.ts`, and rows for its model families. The collect script warns when a release reaches 1000 assets.

### Maintenance

- `scripts/ci/update_model_license_csv.sh` writes the primary file passed with `--csv` and syncs the same content to both platform folders. Auto-detected rows leave the override columns empty.
- OCR, diarization and alignment rows are written by `scripts/{ocr,diarization,alignment}-models/sync_*_license_status.js` from their `sources.csv`.
- Jest checks that every `license_type` has an entry in the terms table, that both platform copies are identical, and that non-manual rows agree with the table.

**Not legal advice** — consumers should verify licenses for their use case.
