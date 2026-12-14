package com.sherpaonnx.provider

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class QnnDeviceTest {

  @Test
  fun read_returnsTheRealValuesTrimmed() {
    val f = QnnDevice.read(34, " QTI ", " SM8650 ", null)
    assertEquals(34, f.androidApi)
    assertEquals("QTI", f.socManufacturer)
    assertEquals("SM8650", f.socModel)
    assertFalse(f.simulated)
  }

  @Test
  fun read_hasNoSocBelowApi31() {
    val f = QnnDevice.read(30, "QTI", "SM8350", null)
    assertNull(f.socManufacturer)
    assertNull(f.socModel)
  }

  @Test
  fun read_emptyBecomesNull() {
    val f = QnnDevice.read(33, "  ", "", null)
    assertNull(f.socManufacturer)
    assertNull(f.socModel)
  }

  @Test
  fun simulation_laysOverTheRealValues() {
    val sim = QnnDevice.Simulation.parse("soc=SM8650;manufacturer=QTI;api=34;runtime=ok")!!
    val f = QnnDevice.read(31, "Spreadtrum", "SC9863A", sim)
    assertTrue(f.simulated)
    assertEquals(34, f.androidApi)
    assertEquals("QTI", f.socManufacturer)
    assertEquals("SM8650", f.socModel)
    assertEquals("ok", sim.runtime)
  }

  @Test
  fun simulation_keepsTheRealValueForAnAbsentKey() {
    val sim = QnnDevice.Simulation.parse("soc=SM8450")!!
    val f = QnnDevice.read(33, "Mediatek", "MT6789", sim)
    assertEquals("SM8450", f.socModel)
    assertEquals("Mediatek", f.socManufacturer)
    assertEquals(33, f.androidApi)
  }

  @Test
  fun simulation_belowApi31DoesNotReportTheRealSocFields() {
    val sim = QnnDevice.Simulation.parse("api=30")!!
    val f = QnnDevice.read(34, "QTI", "SM8650", sim)
    assertEquals(30, f.androidApi)
    assertNull(f.socManufacturer)
    assertNull(f.socModel)
    assertTrue(f.simulated)
  }

  @Test
  fun simulation_emptyIsNoSimulation() {
    assertNull(QnnDevice.Simulation.parse(null))
    assertNull(QnnDevice.Simulation.parse("  "))
  }

  @Test
  fun simulation_refusesBadSpecs() {
    assertThrows(IllegalArgumentException::class.java) { QnnDevice.Simulation.parse("soc") }
    assertThrows(IllegalArgumentException::class.java) { QnnDevice.Simulation.parse("api=x") }
    assertThrows(IllegalArgumentException::class.java) { QnnDevice.Simulation.parse("runtime=maybe") }
    assertThrows(IllegalArgumentException::class.java) { QnnDevice.Simulation.parse("color=red") }
  }
}

class QnnRuntimeTest {

  @Test
  fun parse_readsAProbeResult() {
    val r = QnnRuntime.parse("""{"ok":false,"reason":"library_missing","message":"no lib","simulated":false}""")
    assertFalse(r.ok)
    assertEquals("library_missing", r.reason)
    assertEquals("no lib", r.message)
    assertNull(r.buildId)
    assertNull(r.backendLoaded)
    assertFalse(r.simulated)
  }

  @Test
  fun parse_readsAPrepareResult() {
    val r = QnnRuntime.parse(
      """{"ok":true,"reason":"ok","adspLibraryPath":"/a;/dsp","backendLoaded":true,"systemLoaded":false,"simulated":true}"""
    )
    assertTrue(r.ok)
    assertEquals("/a;/dsp", r.adspLibraryPath)
    assertEquals(true, r.backendLoaded)
    assertEquals(false, r.systemLoaded)
    assertTrue(r.simulated)
  }

  @Test
  fun parse_refusesNothing() {
    assertThrows(IllegalStateException::class.java) { QnnRuntime.parse(null) }
  }

  @Test
  fun skelDir_isValidated() {
    assertNull(QnnRuntime.skelDirOrNull(null))
    assertNull(QnnRuntime.skelDirOrNull("  "))
    assertEquals("/data/skel", QnnRuntime.skelDirOrNull(" /data/skel "))
    assertThrows(IllegalArgumentException::class.java) { QnnRuntime.skelDirOrNull("relative/dir") }
    assertThrows(IllegalArgumentException::class.java) { QnnRuntime.skelDirOrNull("/a;/b") }
    assertThrows(IllegalArgumentException::class.java) { QnnRuntime.skelDirOrNull("/a\n/b") }
  }
}
