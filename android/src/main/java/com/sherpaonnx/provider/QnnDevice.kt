package com.sherpaonnx.provider

/**
 * What the device reports for QNN (Qualcomm SoC manufacturer and model), with an optional
 * test-only simulation. The judgement ("is this a Snapdragon with an HTP?") is made in JS from
 * these facts; this file only reads and shapes them.
 */
object QnnDevice {
  /** The raw facts; `null` for a value the device does not provide (Android below 12). */
  data class Facts(
    val androidApi: Int,
    val socManufacturer: String?,
    val socModel: String?,
    val simulated: Boolean,
  )

  /**
   * Test-only simulation, set with `setDebugQnnSimulation(spec)`. `spec` is `key=value` pairs
   * separated by `;`: `soc` (SoC model), `manufacturer`, `api`, `runtime` (the simulated outcome of
   * the QNN runtime probe: `ok`, `library_missing`, `symbol_missing`, `no_provider`,
   * `backend_create_failed`, `device_create_failed`). A key that is absent keeps the real value.
   */
  data class Simulation(
    val socManufacturer: String?,
    val socModel: String?,
    val androidApi: Int?,
    val runtime: String?,
  ) {
    companion object {
      val RUNTIME_STAGES = setOf(
        "ok", "library_missing", "symbol_missing", "no_provider", "backend_create_failed", "device_create_failed",
      )

      /** `null` for an empty spec (no simulation). Throws [IllegalArgumentException] for a bad one. */
      fun parse(spec: String?): Simulation? {
        val text = spec?.trim().orEmpty()
        if (text.isEmpty()) return null
        var manufacturer: String? = null
        var soc: String? = null
        var api: Int? = null
        var runtime: String? = null
        for (part in text.split(';')) {
          val p = part.trim()
          if (p.isEmpty()) continue
          val eq = p.indexOf('=')
          require(eq > 0) { "Bad QNN simulation entry '$p' (expected key=value)" }
          val key = p.substring(0, eq).trim().lowercase()
          val value = p.substring(eq + 1).trim()
          when (key) {
            "soc" -> soc = value
            "manufacturer" -> manufacturer = value
            "api" -> api = value.toIntOrNull() ?: throw IllegalArgumentException("Bad api '$value'")
            "runtime" -> {
              require(value in RUNTIME_STAGES) { "Bad runtime '$value'" }
              runtime = value
            }
            else -> throw IllegalArgumentException("Unknown QNN simulation key '$key'")
          }
        }
        return Simulation(manufacturer, soc, api, runtime)
      }
    }
  }

  /** Trimmed, or `null` when empty. */
  private fun clean(value: String?): String? = value?.trim()?.takeIf { it.isNotEmpty() }

  /**
   * The facts for this device: the real values, with the simulation's values laid over them.
   * `sdkInt` below 31 has no SoC fields (`Build.SOC_MODEL` is API 31+).
   */
  fun read(sdkInt: Int, socManufacturer: String?, socModel: String?, simulation: Simulation?): Facts {
    val realManufacturer = if (sdkInt >= 31) clean(socManufacturer) else null
    val realModel = if (sdkInt >= 31) clean(socModel) else null
    if (simulation == null) return Facts(sdkInt, realManufacturer, realModel, false)
    // The SoC fields exist only from API 31: a simulated API below that hides the real ones too.
    val api = simulation.androidApi ?: sdkInt
    val keepReal = api >= 31
    return Facts(
      androidApi = api,
      socManufacturer = clean(simulation.socManufacturer) ?: if (keepReal) realManufacturer else null,
      socModel = clean(simulation.socModel) ?: if (keepReal) realModel else null,
      simulated = true,
    )
  }
}

/** The JSON the native QNN runtime calls return (ort/QnnRuntime.h). */
object QnnRuntime {
  data class Result(
    val ok: Boolean,
    val reason: String,
    val message: String?,
    val buildId: String?,
    val adspLibraryPath: String?,
    val backendLoaded: Boolean?,
    val systemLoaded: Boolean?,
    val simulated: Boolean,
  )

  /** A result that cannot be read is a failed call, not a silent `ok: false`. */
  fun parse(json: String?): Result {
    val o = org.json.JSONObject(json ?: throw IllegalStateException("The native QNN call returned nothing"))
    fun str(key: String) = o.optString(key, "").takeIf { it.isNotEmpty() }
    return Result(
      ok = o.optBoolean("ok", false),
      reason = o.optString("reason", ""),
      message = str("message"),
      buildId = str("buildId"),
      adspLibraryPath = str("adspLibraryPath"),
      backendLoaded = if (o.has("backendLoaded")) o.optBoolean("backendLoaded") else null,
      systemLoaded = if (o.has("systemLoaded")) o.optBoolean("systemLoaded") else null,
      simulated = o.optBoolean("simulated", false),
    )
  }

  /**
   * The skel directory an app passes: absolute, no `;` (the ADSP_LIBRARY_PATH separator), no line
   * break. `null` or blank is no directory.
   */
  fun skelDirOrNull(skelDir: String?): String? {
    val d = skelDir?.trim().orEmpty()
    if (d.isEmpty()) return null
    require(d.startsWith("/")) { "skelDir must be an absolute path" }
    require(!d.contains(';') && !d.contains('\n') && !d.contains('\r')) {
      "skelDir must not contain ';' or a line break"
    }
    return d
  }
}
