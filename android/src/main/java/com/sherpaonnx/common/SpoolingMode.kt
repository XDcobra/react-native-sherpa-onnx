package com.sherpaonnx.common

enum class SpoolingMode {
  OFF,
  AUTO,
  ON;

  fun rawValue(): String =
    when (this) {
      OFF -> "off"
      AUTO -> "auto"
      ON -> "on"
    }

  companion object {
    /**
     * The mode a native create took (`nativeLiveSpoolingMode`: 0 off, 1 auto, 2 on). The native
     * create is the one parser of the mode string; Kotlin never parses it again.
     */
    fun fromNative(value: Int): SpoolingMode =
      when (value) {
        0 -> OFF
        1 -> AUTO
        else -> ON
      }
  }
}
