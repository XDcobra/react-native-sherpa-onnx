package com.sherpaonnx.audio

import android.media.AudioDeviceInfo
import com.sherpaonnx.audio.session.AudioInputDevices
import com.sherpaonnx.audio.session.InputDeviceSnapshot
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class AudioInputDevicesTest {

  private fun dev(id: Int, type: Int, name: String? = "SM-A035F", address: String? = "", source: Boolean = true) =
    InputDeviceSnapshot(id, type, name, address, source)

  // The four entries the Galaxy A03 (Android 13) reports to an app.
  private val a03 = listOf(
    dev(8, AudioDeviceInfo.TYPE_BUILTIN_MIC, address = "bottom"),
    dev(9, AudioDeviceInfo.TYPE_TELEPHONY),
    dev(10, AudioDeviceInfo.TYPE_BUILTIN_MIC, address = "back"),
    dev(13, AudioDeviceInfo.TYPE_REMOTE_SUBMIX, address = "0"),
  )

  @Test
  fun telephonyAndRemoteSubmixAreNotRecordable() {
    assertFalse(AudioInputDevices.isRecordable(a03[1]))
    assertFalse(AudioInputDevices.isRecordable(a03[3]))
    assertTrue(AudioInputDevices.isRecordable(a03[0]))
  }

  @Test
  fun sinksAreNotInputs() {
    assertFalse(AudioInputDevices.isRecordable(dev(1, AudioDeviceInfo.TYPE_BUILTIN_MIC, source = false)))
  }

  @Test
  fun a03KeepsOnlyTheBuiltInMicsAndNamesThemByPosition() {
    val listed = AudioInputDevices.list(a03)
    assertEquals(listOf(8, 10), listed.map { it.id })
    assertEquals(
      listOf("Built-in microphone (bottom)", "Built-in microphone (back)"),
      listed.map { it.name },
    )
  }

  @Test
  fun builtInWithoutAddressIsPlain() {
    val listed = AudioInputDevices.list(listOf(dev(1, AudioDeviceInfo.TYPE_BUILTIN_MIC, address = null)))
    assertEquals("Built-in microphone", listed.single().name)
  }

  @Test
  fun identicalNamesGetANumber() {
    val listed = AudioInputDevices.list(
      listOf(
        dev(1, AudioDeviceInfo.TYPE_BUILTIN_MIC, address = ""),
        dev(2, AudioDeviceInfo.TYPE_BUILTIN_MIC, address = ""),
      ),
    )
    assertEquals(listOf("Built-in microphone 1", "Built-in microphone 2"), listed.map { it.name })
  }

  @Test
  fun externalInputsKeepTheirProductName() {
    val listed = AudioInputDevices.list(
      listOf(
        dev(1, AudioDeviceInfo.TYPE_BLUETOOTH_SCO, name = "soundcore R50i"),
        dev(2, AudioDeviceInfo.TYPE_USB_HEADSET, name = "Yeti"),
        dev(3, AudioDeviceInfo.TYPE_WIRED_HEADSET, name = "Headset"),
        dev(4, AudioDeviceInfo.TYPE_USB_DEVICE, name = " "),
      ),
    )
    assertEquals(
      listOf("soundcore R50i", "Yeti", "Wired headset microphone", "USB microphone"),
      listed.map { it.name },
    )
  }
}
