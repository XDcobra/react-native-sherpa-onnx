#pragma once

#include <string>

/**
 * The input-casing modes of the punctuation engines and their per-family defaults, in one place for
 * the native layers (iOS uses it; Kotlin mirrors the same four names in PunctuationTextInputNormalization,
 * which a jest guard compares with this header). The lowercasing itself stays on the platform: C++ has
 * no Unicode case mapping here.
 *
 * Offline CT-Transformer looks tokens up in lowercase itself and keeps the input casing in its output,
 * so it defaults to "none". Online CNN-BiLSTM is trained on lowercase text, so it defaults to "lower".
 */
namespace sherpaonnx {
namespace punct_text {

constexpr const char* kInputModeNone = "none";
constexpr const char* kInputModeLower = "lower";
constexpr const char* kDefaultInputModeOffline = kInputModeNone;
constexpr const char* kDefaultInputModeOnline = kInputModeLower;

/** `none` or `lower` when the raw mode is exactly one of them, else the default (null or empty included). */
inline std::string ResolvePunctuationTextInputMode(const char* mode, const char* default_mode) {
  if (mode != nullptr) {
    const std::string value(mode);
    if (value == kInputModeNone || value == kInputModeLower) return value;
  }
  return std::string(default_mode != nullptr ? default_mode : kInputModeNone);
}

}  // namespace punct_text
}  // namespace sherpaonnx
