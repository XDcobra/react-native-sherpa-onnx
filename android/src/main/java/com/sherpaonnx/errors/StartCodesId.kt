package com.sherpaonnx.errors

/**
 * Kotlin mirror of the C++ `StartCodesId` (`android/src/main/cpp/common/LiveStartCodes.h`): the
 * int a starter passes to the one JNI start entry to pick its code table. The order is an ABI
 * between Kotlin and C++; `src/__tests__/startCodesIdAbi.test.ts` fails when the two lists
 * differ in name or order, so add a row in both files at the same position.
 */
object StartCodesId {
  const val SttOnline: Int = 0
  const val SttOnlineTextOut: Int = 1
  const val SttOfflineLive: Int = 2
  const val SttOfflineLiveTextOut: Int = 3
  const val SttOfflineLiveSegment: Int = 4
  const val Kws: Int = 5
  const val KwsTextOut: Int = 6
  const val Vad: Int = 7
  const val Diarization: Int = 8
  const val EnhancementOnline: Int = 9
  const val EnhancementOfflineLive: Int = 10
  const val EnhancementOfflineLiveSegment: Int = 11
  const val Separation: Int = 12
  const val SeparationSegment: Int = 13
  const val LanguageId: Int = 14
  const val AudioTagging: Int = 15
  const val SpeakerIdentification: Int = 16
  const val SpeakerIdentificationSegment: Int = 17
  const val TtsLive: Int = 18
  const val TtsLiveAudioOut: Int = 19
  const val TtsLiveSegment: Int = 20
  const val PunctuationOnline: Int = 21
  const val PunctuationOfflineLive: Int = 22
  const val PunctuationOfflineLiveSegment: Int = 23
  const val PcmPlayer: Int = 24
  const val Segmentation: Int = 25

  /** One past the last id; the C++ `StartCodesId::Count`. */
  const val COUNT: Int = 26
}
