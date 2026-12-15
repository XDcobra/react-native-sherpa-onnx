package com.sherpaonnx.provider

/**
 * The QNN device facts. They are read natively, once (`ro.soc.manufacturer`, `ro.soc.model` of
 * Android 12+, normalized through the SDK's one SoC table, ort/QnnRuntime.h), and the debug
 * simulation lays its values over them natively too, so the provider pre-check and JS see the
 * same facts. This file only shapes the native JSON for the bridge.
 */
object QnnDevice {
  data class Facts(
    val platform: String,
    val androidApi: Int,
    val socManufacturer: String?,
    val socModel: String?,
    val soc: String?,
    val htpArch: String?,
    val isQualcomm: Boolean,
    val reason: String,
    val simulated: Boolean,
  )

  /** A result that cannot be read is a failed call. */
  fun parseFacts(json: String?): Facts {
    val o = org.json.JSONObject(json ?: throw IllegalStateException("The native QNN device facts are empty"))
    fun str(key: String) = if (o.isNull(key)) null else o.optString(key, "").takeIf { it.isNotEmpty() }
    return Facts(
      platform = o.optString("platform", "android"),
      androidApi = o.optInt("androidApi", 0),
      socManufacturer = str("socManufacturer"),
      socModel = str("socModel"),
      soc = str("soc"),
      htpArch = str("htpArch"),
      isQualcomm = o.optBoolean("isQualcomm", false),
      reason = o.optString("reason", ""),
      simulated = o.optBoolean("simulated", false),
    )
  }

  fun factsToMap(f: Facts): com.facebook.react.bridge.WritableMap {
    val map = com.facebook.react.bridge.Arguments.createMap()
    map.putString("platform", f.platform)
    map.putInt("androidApi", f.androidApi)
    fun put(key: String, v: String?) = if (v != null) map.putString(key, v) else map.putNull(key)
    put("socManufacturer", f.socManufacturer)
    put("socModel", f.socModel)
    put("soc", f.soc)
    put("htpArch", f.htpArch)
    map.putBoolean("isQualcomm", f.isQualcomm)
    map.putString("reason", f.reason)
    map.putBoolean("simulated", f.simulated)
    return map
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

  /** Native request errors reject the promise. Load failures remain ordinary results. */
  fun parsePrepare(json: String?): Result {
    val result = parse(json)
    require(result.reason != "invalid_request") { result.message ?: "Invalid QNN runtime directory" }
    return result
  }

  /** Check syntax before JNI. Native preparation checks directory access even in simulation. */
  fun directoryOrNull(key: String, value: String?): String? {
    val dir = value?.trim() ?: return null
    require(dir.startsWith("/") && ".." !in dir.split('/')) {
      "$key must be an absolute directory without traversal"
    }
    require(value.none { it == ';' || it == '\n' || it == '\r' || it == '\u0000' }) {
      "$key must not contain ';', NUL or a line break"
    }
    return dir
  }
}
