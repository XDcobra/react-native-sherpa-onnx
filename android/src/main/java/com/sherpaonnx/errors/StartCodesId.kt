package com.sherpaonnx.errors

/**
 * Kotlin mirror of the C++ `StartCodesId` (`android/src/main/cpp/common/LiveStartCodes.h`): the
 * int a starter passes to the one JNI start entry to pick its module's code table
 * (`<MODULE>_BUFFER_NOT_FOUND`, ...). The order is an ABI between Kotlin and C++;
 * `src/__tests__/startCodesIdAbi.test.ts` fails when the two lists differ in name or order, so
 * add a row in both files at the same position.
 */
object StartCodesId {
  const val Stt: Int = 0
  const val Kws: Int = 1
  const val Vad: Int = 2
  const val Diarization: Int = 3
  const val Enhancement: Int = 4
  const val Separation: Int = 5
  const val LanguageId: Int = 6
  const val AudioTagging: Int = 7
  const val SpeakerIdentification: Int = 8
  const val Tts: Int = 9
  const val Punctuation: Int = 10
  const val PcmPlayer: Int = 11
  const val Segmentation: Int = 12

  /** One past the last id; the C++ `StartCodesId::Count`. */
  const val COUNT: Int = 13
}
