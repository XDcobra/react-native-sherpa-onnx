/** Error codes of the bundled assets API (listing and reading packaged model folders). */
export const AssetsErrorCode = {
  LIST_FAILED: 'ASSETS_LIST_FAILED',
  LIST_MODELS_FAILED: 'ASSETS_LIST_MODELS_FAILED',
  PATH_REQUIRED: 'ASSETS_PATH_REQUIRED',
  PATH_RESOLVE_FAILED: 'ASSETS_PATH_RESOLVE_FAILED',
  READ_FAILED: 'ASSETS_READ_FAILED',
} as const;

export type AssetsErrorCode =
  (typeof AssetsErrorCode)[keyof typeof AssetsErrorCode];

/** Error codes shared by every pipeline start and control call. */
export const PipelineErrorCode = {
  FAILED: 'PIPELINE_FAILED',
  FLUSH_FAILED: 'PIPELINE_FLUSH_FAILED',
  NOT_FOUND: 'PIPELINE_NOT_FOUND',
  NOT_RUNNING: 'PIPELINE_NOT_RUNNING',
  OFFLINE_SEGMENTATION_REQUIRED: 'PIPELINE_OFFLINE_SEGMENTATION_REQUIRED',
  RESET_FAILED: 'PIPELINE_RESET_FAILED',
  STATUS_FAILED: 'PIPELINE_STATUS_FAILED',
  STOP_FAILED: 'PIPELINE_STOP_FAILED',
} as const;

export type PipelineErrorCode =
  (typeof PipelineErrorCode)[keyof typeof PipelineErrorCode];

/** Error codes of the execution provider request and probes. */
export const ProviderErrorCode = {
  INVALID_REQUEST: 'PROVIDER_INVALID_REQUEST',
  LIST_FAILED: 'PROVIDER_LIST_FAILED',
  QNN_DEVICE_INFO_FAILED: 'PROVIDER_QNN_DEVICE_INFO_FAILED',
  QNN_RUNTIME_FAILED: 'PROVIDER_QNN_RUNTIME_FAILED',
  /** `PROVIDER_<LABEL>_PROBE_FAILED`: a probe run of that accelerator failed (labels below). */
  COREML_PROBE_FAILED: 'PROVIDER_COREML_PROBE_FAILED',
  NNAPI_PROBE_FAILED: 'PROVIDER_NNAPI_PROBE_FAILED',
  QNN_PROBE_FAILED: 'PROVIDER_QNN_PROBE_FAILED',
  XNNPACK_PROBE_FAILED: 'PROVIDER_XNNPACK_PROBE_FAILED',
} as const;

export type ProviderErrorCode =
  (typeof ProviderErrorCode)[keyof typeof ProviderErrorCode];
