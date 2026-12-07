package com.sherpaonnx.provider

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

/** Which entry a probe tests and how the native result is read. */
class ProviderProbeTest {

  @Test
  fun entryFor_defaultsToTheBareName() {
    assertEquals("nnapi", ProviderProbe.entryFor("nnapi", null))
    assertEquals("nnapi", ProviderProbe.entryFor("nnapi", ""))
    assertEquals("nnapi", ProviderProbe.entryFor("nnapi", "   "))
  }

  @Test
  fun entryFor_takesTheSameEntriesAsEngines() {
    assertEquals("xnnpack:/data/x.config", ProviderProbe.entryFor("xnnpack", "xnnpack:/data/x.config"))
    assertEquals("XNNPACK", ProviderProbe.entryFor("xnnpack", "XNNPACK"))
    assertEquals("qnn: /a b/c", ProviderProbe.entryFor("qnn", " qnn: /a b/c "))
  }

  @Test
  fun entryFor_refusesAnotherProvider() {
    val e = assertThrows(ProviderProbe.InvalidEntryException::class.java) {
      ProviderProbe.entryFor("nnapi", "xnnpack:/x")
    }
    assertTrue(e.message!!.contains("nnapi"))
    assertThrows(ProviderProbe.InvalidEntryException::class.java) { ProviderProbe.entryFor("nnapi", "cpu") }
  }

  @Test
  fun nameOf_isLowerCaseAndStopsAtTheFirstColon() {
    assertEquals("coreml", ProviderProbe.nameOf("CoreML:C:/x"))
    assertEquals("cpu", ProviderProbe.nameOf(" cpu "))
  }

  @Test
  fun parse_readsTheThreeAnswers() {
    val r = ProviderProbe.parse("""{"providerCompiled":true,"hasAccelerator":false,"canInit":true}""")
    assertTrue(r.providerCompiled)
    assertFalse(r.hasAccelerator)
    assertTrue(r.canInit)
    assertNull(r.reason)
    assertNull(r.message)
  }

  @Test
  fun parse_readsReasonAndMessage() {
    val r = ProviderProbe.parse(
      """{"providerCompiled":true,"hasAccelerator":true,"canInit":false,"reason":"no_nodes","message":"took none"}""",
    )
    assertFalse(r.canInit)
    assertEquals("no_nodes", r.reason)
    assertEquals("took none", r.message)
  }

  @Test
  fun parse_failsOnGarbageInsteadOfAnswering() {
    assertThrows(Exception::class.java) { ProviderProbe.parse(null) }
    assertThrows(Exception::class.java) { ProviderProbe.parse("not json") }
  }
}
