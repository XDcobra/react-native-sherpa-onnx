# Model licenses

Licence data for the prebuilt model assets, bundled with the library.

**Import:** `react-native-sherpa-onnx/licenses`

| Doc | Question it answers |
| --- | --- |
| **This page** | What does a model's licence allow, and who should be credited? |
| [THIRD_PARTY_LICENSES/README.md](../THIRD_PARTY_LICENSES/README.md) | CSV columns, licence types and obligations table |

> [!CAUTION]
> Not legal advice. A row says `unknown` where the licence could not be verified. Check the licence for your use case.

---

## API reference

### `getModelLicenses()`

```ts
getModelLicenses(): Promise<ModelLicense[]>
```

```ts
import { getModelLicenses } from 'react-native-sherpa-onnx/licenses';

const licenses = await getModelLicenses();
const row = licenses.find((l) => l.assetName === 'wespeaker_en_voxceleb_resnet34.onnx');
```

Reads all bundled licence files (about 3500 rows) and returns one record per asset. A file that cannot be read is skipped with a console warning.

### `parseModelLicenseCsv()`

```ts
parseModelLicenseCsv(csv: string): ModelLicense[]
```

```ts
const rows = parseModelLicenseCsv(csvText);
```

Parses one licence CSV (same format as the bundled files); columns are matched by header name.

### `ModelLicense`

| Field | Type | Meaning |
| --- | --- | --- |
| `assetName` | `string` | Release asset name. |
| `licenseType` | `string` | Licence id, e.g. `cc-by-4.0`. |
| `commercialUse` | `'yes' \| 'no' \| 'unknown'` | The licence permits commercial use when the obligations are met. |
| `obligations` | `LicenseObligation[]` | `attribution`, `license_notice`, `share_alike`, `copyleft`, `use_restrictions`. |
| `creator` | `string \| null` | Who made the model, if known. |
| `sourceUrl` | `string \| null` | Where the model comes from. |
| `licenseUrl` | `string \| null` | Where the licence was verified. |
| `convertedBy` | `string \| null` | Who converted it for sherpa-onnx. |
| `confidence` | `string` | `high`, `medium` or `low`. |
| `detectionSource` | `string` | `manual` or the automatic source. |

The bundled CSV files keep their snake_case column headers (`asset_name`, `license_type`, ...); the parser maps them to the camelCase fields above.

Empty CSV cells for `obligations`, `creator`, `sourceUrl` and `convertedBy` are derived from `licenseType` and the asset name; a value in the CSV overrides the derived one. `null` means unknown, nothing is guessed.

`funasr-model-license-1.1` (SenseVoice and other FunASR models) carries `attribution` (name the source, the author and the model names) and `use_restrictions` (a conduct clause ends the licence if you denigrate the models). Details are in the [licence types table](../THIRD_PARTY_LICENSES/README.md#license-types-commercial-use-and-obligations).

The row `lexicon-en-us.txt` (the English lexicon of the `tts-models` release) is `apache-2.0` with `low` confidence: its header says it is built from CMUdict and eSpeak NG's `en_list`, but the release names no licence, so the value follows the licence of the sherpa-onnx project that publishes it (maintainer decision, see [k2-fsa/sherpa-onnx#4247](https://github.com/k2-fsa/sherpa-onnx/issues/4247)).

### Deciding what to allow

`commercialUse` alone is not enough: `yes` still carries duties. A typical app policy allows `commercialUse === 'yes'` with `attribution`, `license_notice`, `use_restrictions` and `share_alike` (models used unchanged), shows the credit, and excludes `copyleft`, `no` and `unknown`.

```ts
const allowed = (l: ModelLicense) =>
  l.commercialUse === 'yes' && !l.obligations.includes('copyleft');
```

### `LIBYUV_LICENSE` and `LIBVPX_LICENSE`

```ts
const LIBYUV_LICENSE: Readonly<{ name: 'libyuv'; license: 'BSD-3-Clause'; url: string }>;
const LIBVPX_LICENSE: Readonly<{ name: 'libvpx'; license: 'BSD-3-Clause'; url: string }>;
```

```ts
import { LIBYUV_LICENSE, LIBVPX_LICENSE } from 'react-native-sherpa-onnx/licenses';
const videoLibraryCredits = [LIBYUV_LICENSE, LIBVPX_LICENSE];
```

Each record provides the library name, licence identifier, and upstream project URL for an app's credits. The full licence and patent notices are in [Third-party licences](../THIRD_PARTY_LICENSES/README.md).

## Types

- `CommercialUse` — The commercial-use classification recorded in a `ModelLicense` row.
