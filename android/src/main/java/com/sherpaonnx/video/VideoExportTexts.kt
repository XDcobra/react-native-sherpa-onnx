package com.sherpaonnx.video

import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.fileio.DemuxableOpenedSource
import org.json.JSONArray
import org.json.JSONObject

/**
 * `texts[]` of exportVideo / exportVideoFrame for JNI: one JSON string that the
 * native text stage parses (E26). A `style.fontFile` `FileSource` is resolved to
 * a path here; the opened source goes to [opened] and the caller closes it
 * after the export. Nothing is rasterised on this side.
 */
internal object VideoExportTexts {
  fun toJson(
    texts: ReadableArray?,
    resolveFont: (ReadableMap) -> DemuxableOpenedSource,
    opened: MutableList<DemuxableOpenedSource>,
  ): String? {
    if (texts == null || texts.size() == 0) return null
    val out = JSONArray()
    for (i in 0 until texts.size()) {
      val t = texts.getMap(i) ?: throw IllegalArgumentException("texts[$i] must be an object")
      val map = t.toHashMap()
      val style = t.getMap("style")
      if (style != null && style.hasKey("fontFile") && !style.isNull("fontFile")) {
        val file = style.getMap("fontFile")
          ?: throw IllegalArgumentException("texts[$i].style.fontFile must be a FileSource")
        val src = resolveFont(file)
        opened.add(src)
        @Suppress("UNCHECKED_CAST")
        val styleMap = map["style"] as? MutableMap<String, Any?>
        styleMap?.put("fontFile", src.path)
      }
      out.put(JSONObject(map))
    }
    return out.toString()
  }
}
