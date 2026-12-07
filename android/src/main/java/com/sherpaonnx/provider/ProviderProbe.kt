package com.sherpaonnx.provider

import org.json.JSONObject

/**
 * The bridge side of the shared native provider probe (ort/ProviderProbe.h): which entry a probe
 * function tests, and the result JSON the native probe returns. The probe itself is native
 * (`nativeProbeProvider`); there is no ONNX Runtime Java call in it.
 */
object ProviderProbe {
  /** What every `get*Support` resolves with. `reason` and `message` are set when `canInit` is false. */
  data class Result(
    val providerCompiled: Boolean,
    val hasAccelerator: Boolean,
    val canInit: Boolean,
    val reason: String?,
    val message: String?,
  )

  /** A probe function was given an entry that names another provider (`PROVIDER_INVALID_REQUEST`). */
  class InvalidEntryException(message: String) : IllegalArgumentException(message)

  /** Provider name of an entry: `Coreml:<file>` -> `coreml`. */
  fun nameOf(entry: String): String = entry.substringBefore(':').trim().lowercase()

  /**
   * The entry the probe of provider `name` tests: the caller's `<name>:<file>` (the same entries
   * the engines take), or just `name`. An entry that names another provider is refused.
   */
  fun entryFor(name: String, provider: String?): String {
    val entry = provider?.trim().orEmpty()
    if (entry.isEmpty()) return name
    if (nameOf(entry) != name) {
      throw InvalidEntryException("The $name probe takes '$name' or '$name:<file>', not '$entry'")
    }
    return entry
  }

  /** The native probe's JSON; a result that cannot be read is a failed probe, not a silent false. */
  fun parse(json: String?): Result {
    val o = JSONObject(json ?: throw IllegalStateException("The native probe returned nothing"))
    return Result(
      providerCompiled = o.optBoolean("providerCompiled", false),
      hasAccelerator = o.optBoolean("hasAccelerator", false),
      canInit = o.optBoolean("canInit", false),
      reason = o.optString("reason", "").takeIf { it.isNotEmpty() },
      message = o.optString("message", "").takeIf { it.isNotEmpty() },
    )
  }
}
