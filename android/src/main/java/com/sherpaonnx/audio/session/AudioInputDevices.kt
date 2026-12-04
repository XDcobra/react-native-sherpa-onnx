package com.sherpaonnx.audio.session

import android.media.AudioDeviceInfo

/** What the listing needs from an [AudioDeviceInfo]; plain data so the rules run in JVM tests. */
data class InputDeviceSnapshot(
  val id: Int,
  val type: Int,
  val productName: String?,
  val address: String?,
  val isSource: Boolean,
)

/** An input an app can record from, with a name that tells it apart from its siblings. */
data class ListedInput(val id: Int, val type: Int, val name: String)

/**
 * Which `AudioManager.getDevices(GET_DEVICES_INPUTS)` entries the SDK offers, and how it names them.
 *
 * The list is the audio policy's routing table, not a list of microphones: it also holds entries an
 * app can never record from with the capture the SDK uses (an `AudioRecord` on
 * `VOICE_RECOGNITION`): the voice-call receive path (`TYPE_TELEPHONY`; starting a recorder on it
 * fails with "microphone in use by another process"), the system's remote submix, tuners and
 * similar sources. Those are left out.
 */
object AudioInputDevices {
  private val NOT_RECORDABLE = setOf(
    AudioDeviceInfo.TYPE_TELEPHONY,
    AudioDeviceInfo.TYPE_REMOTE_SUBMIX,
    AudioDeviceInfo.TYPE_FM_TUNER,
    AudioDeviceInfo.TYPE_TV_TUNER,
    AudioDeviceInfo.TYPE_BUS,
    AudioDeviceInfo.TYPE_IP,
    TYPE_ECHO_REFERENCE,
  )

  /** `AudioDeviceInfo.TYPE_ECHO_REFERENCE` (API 33), spelled out for older compile targets. */
  private const val TYPE_ECHO_REFERENCE = 28

  fun isRecordable(device: InputDeviceSnapshot): Boolean =
    device.isSource && device.type !in NOT_RECORDABLE

  /** The recordable inputs in policy order, each with a distinguishing name. */
  fun list(devices: List<InputDeviceSnapshot>): List<ListedInput> {
    val usable = devices.filter(::isRecordable)
    val labels = usable.map { baseName(it) }
    val seen = HashMap<String, Int>()
    return usable.mapIndexed { i, device ->
      val label = labels[i]
      val dup = labels.count { it == label } > 1
      val n = (seen[label] ?: 0) + 1
      seen[label] = n
      ListedInput(device.id, device.type, if (dup) "$label $n" else label)
    }
  }

  private fun baseName(device: InputDeviceSnapshot): String {
    val product = device.productName?.trim().orEmpty()
    return when (device.type) {
      // The product name of a built-in mic is the phone model, the same for every one of them;
      // the address says where the microphone sits.
      AudioDeviceInfo.TYPE_BUILTIN_MIC -> builtInName(device.address)
      AudioDeviceInfo.TYPE_WIRED_HEADSET -> "Wired headset microphone"
      AudioDeviceInfo.TYPE_USB_DEVICE,
      AudioDeviceInfo.TYPE_USB_ACCESSORY,
      AudioDeviceInfo.TYPE_USB_HEADSET -> product.ifEmpty { "USB microphone" }
      AudioDeviceInfo.TYPE_BLUETOOTH_SCO,
      AudioDeviceInfo.TYPE_BLE_HEADSET -> product.ifEmpty { "Bluetooth headset" }
      AudioDeviceInfo.TYPE_LINE_ANALOG,
      AudioDeviceInfo.TYPE_LINE_DIGITAL -> product.ifEmpty { "Line input" }
      else -> product.ifEmpty { "Input ${device.id}" }
    }
  }

  private fun builtInName(address: String?): String {
    val where = when (address?.trim()?.lowercase().orEmpty()) {
      "" -> null
      "bottom" -> "bottom"
      "top" -> "top"
      "back" -> "back"
      "front" -> "front"
      "both" -> "bottom and top"
      else -> address!!.trim()
    }
    return if (where == null) "Built-in microphone" else "Built-in microphone ($where)"
  }
}
