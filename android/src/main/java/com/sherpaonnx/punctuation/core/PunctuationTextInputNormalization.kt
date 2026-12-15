package com.sherpaonnx.punctuation.core

import java.util.Locale

/**
 * Input casing applied before punctuation inference. The default depends on the model family:
 * offline CT-Transformer looks tokens up in lowercase itself and keeps the input casing in its
 * output, so it defaults to [MODE_NONE]. Online CNN-BiLSTM is trained on lowercase text, so it
 * defaults to [MODE_LOWER].
 *
 * The mode names and defaults mirror `punctuation/punct-text-input-mode.h`, the shared C++ table the
 * iOS layer reads; a jest guard (nativeMicroHelpersGuard) fails when the two drift. Only the Unicode
 * lowercasing is platform code.
 */
object PunctuationTextInputNormalization {
  const val MODE_NONE = "none"
  const val MODE_LOWER = "lower"
  const val DEFAULT_MODE_OFFLINE = MODE_NONE
  const val DEFAULT_MODE_ONLINE = MODE_LOWER

  fun resolve(mode: String?, default: String): String {
    return when (mode) {
      MODE_NONE, MODE_LOWER -> mode
      else -> default
    }
  }

  /** Called by the native offline buffer path and the string path below. */
  @JvmStatic
  fun lowercase(text: String): String = text.lowercase(Locale.ROOT)

  fun normalize(text: String, mode: String?, default: String): String {
    return when (resolve(mode, default)) {
      MODE_NONE -> text
      else -> lowercase(text)
    }
  }
}
