package com.sherpaonnx.assets.core

internal object AssetHintInferer {
  private val sttHints = listOf(
    "zipformer",
    "paraformer",
    "nemo",
    "parakeet",
    "whisper",
    "wenet",
    "sensevoice",
    "sense-voice",
    "sense",
    "funasr",
    "transducer",
    "ctc",
    "asr",
  )

  private val ttsHints = listOf(
    "vits",
    "piper",
    "matcha",
    "kokoro",
    "kitten",
    "pocket",
    "zipvoice",
    "melo",
    "coqui",
    "mms",
    "tts",
  )

  private val enhancementHints = listOf(
    "gtcrn",
    "dpdfnet",
  )

  /** Subtitle / forced CTC alignment (wav2vec2 bundles). Must run before STT heuristics. */
  private val alignmentHints = listOf(
    "wav2vec2",
  )

  /**
   * Voice activity detection bundles (Sherpa / Silero / Tencent-style names).
   * Must run before STT/TTS heuristics so generic "vad" tokens are not misclassified.
   */
  private val vadHints = listOf(
    "silero_vad",
    "silero-vad",
    "silero",
    "ten-vad",
    "tenvad",
    "sherpa_vad",
    "sherpa-vad",
    "vad-int8",
    "vad_float",
    "voice_activity",
    "voice-activity",
    "vad",
  )

  /**
   * Keyword spotting packs (`kws-models` release). Must run before STT heuristics:
   * folder names often contain `zipformer` and would otherwise be mis-hinted as `stt`.
   */
  private val kwsHints = listOf(
    "kws",
    "keyword-spot",
    "keyword_spot",
    "wake-word",
    "wake_word",
  )

  /**
   * Audio tagging packs. Must run before STT heuristics: zipformer AT folders
   * contain `zipformer` and would otherwise be mis-hinted as `stt`.
   */
  private val audioTaggingHints = listOf(
    "audio-tagging",
    "audiotagging",
  )

  /**
   * Speaker diarization packs (pyannote / reverb segmentation, NeMo Sortformer).
   * Must run before STT heuristics: Sortformer packs contain `nemo`.
   */
  private val diarizationHints = listOf(
    "pyannote",
    "diarization",
    "sortformer",
    "speaker-segmentation",
    "speaker_segmentation",
  )

  /**
   * Speaker embedding / verification models (NeMo TitaNet, WeSpeaker, 3D-Speaker).
   * Must run before STT heuristics: TitaNet / SpeakerNet files start with `nemo_`.
   */
  private val speakerEmbeddingHints = listOf(
    "titanet",
    "speakernet",
    "speakerverification",
    "wespeaker",
    "3dspeaker",
    "campplus",
    "cam++",
    "eres2net",
    "speaker-embedding",
    "speaker_embedding",
  )

  fun inferModelHint(folderName: String): String {
    val name = folderName.lowercase()
    if (alignmentHints.any { name.contains(it) }) {
      return "alignment"
    }
    if (vadHints.any { name.contains(it) }) {
      return "vad"
    }
    if (kwsHints.any { name.contains(it) }) {
      return "kws"
    }
    if (audioTaggingHints.any { name.contains(it) } ||
      (name.contains("ced") && name.contains("tagging"))
    ) {
      return "audiotagging"
    }
    if (diarizationHints.any { name.contains(it) }) {
      return "diarization"
    }
    if (speakerEmbeddingHints.any { name.contains(it) }) {
      return "speakerembedding"
    }
    val isStt = sttHints.any { name.contains(it) }
    val isTts = ttsHints.any { name.contains(it) }
    val isEnhancement = enhancementHints.any { name.contains(it) }

    return when {
      isStt && !isTts -> "stt"
      isTts && !isStt -> "tts"
      isEnhancement && !isStt && !isTts -> "enhancement"
      else -> "unknown"
    }
  }
}
