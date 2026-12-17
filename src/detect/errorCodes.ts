/** Error codes of the model detection API. */
export const DetectErrorCode = {
  FAILED: 'DETECT_FAILED',
  VALIDATE_FAILED: 'DETECT_VALIDATE_FAILED',
} as const;

export type DetectErrorCode =
  (typeof DetectErrorCode)[keyof typeof DetectErrorCode];
