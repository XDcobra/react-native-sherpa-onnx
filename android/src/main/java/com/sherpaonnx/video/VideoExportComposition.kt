package com.sherpaonnx.video

import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.fileio.DemuxableOpenedSource
import org.json.JSONArray
import org.json.JSONObject

/**
 * The composition of exportVideo / exportVideoFrame / renderVideoThumbnails /
 * the preview (E24: `{ sources, pieces, layers }`, built by JS) as one JSON
 * string for the native `ParseCompositionJson`. An image source's FileSource
 * is resolved to a path here; the opened source goes to [opened] and the caller
 * closes it after the call (the preview: when the player is released). Videos
 * are offline VideoBuffers already. Nothing is decoded on this side.
 */
internal object VideoExportComposition {
  fun toJson(
    options: ReadableMap?,
    resolve: (ReadableMap) -> DemuxableOpenedSource,
    opened: MutableList<DemuxableOpenedSource>,
  ): String? {
    if (options == null || !options.hasKey("composition") || options.isNull("composition")) {
      return null
    }
    val c = options.getMap("composition") ?: return null
    val out = JSONObject()
    val sources = JSONArray()
    val list = if (c.hasKey("sources") && !c.isNull("sources")) c.getArray("sources") else null
    if (list != null) {
      for (i in 0 until list.size()) {
        val s = list.getMap(i) ?: throw IllegalArgumentException("composition source $i")
        if (s.hasKey("image") && !s.isNull("image")) {
          val file = s.getMap("image")
            ?: throw IllegalArgumentException("composition source $i: image must be a FileSource")
          val src = resolve(file)
          opened.add(src)
          sources.put(JSONObject().put("image", src.path))
        } else {
          sources.put(JSONObject().put("video", s.getString("video") ?: ""))
        }
      }
    }
    out.put("sources", sources)
    if (c.hasKey("pieces") && !c.isNull("pieces")) {
      val pieces = JSONArray()
      val p = c.getArray("pieces")!!
      for (i in 0 until p.size()) pieces.put(p.getDouble(i).toInt())
      out.put("pieces", pieces)
    }
    if (c.hasKey("layers") && !c.isNull("layers")) {
      val layers = JSONArray()
      val l = c.getArray("layers")!!
      for (i in 0 until l.size()) {
        val map = l.getMap(i) ?: continue
        layers.put(JSONObject(map.toHashMap()))
      }
      out.put("layers", layers)
    }
    // E25: the colour, with the LUT FileSources of `luts` resolved to paths.
    if (c.hasKey("colour") && !c.isNull("colour")) {
      val col = c.getMap("colour")!!
      val colour = JSONObject(col.toHashMap())
      val paths = JSONArray()
      val luts = if (col.hasKey("luts") && !col.isNull("luts")) col.getArray("luts") else null
      if (luts != null) {
        for (i in 0 until luts.size()) {
          val file = luts.getMap(i)
            ?: throw IllegalArgumentException("colour.luts[$i] must be a FileSource")
          val src = resolve(file)
          opened.add(src)
          paths.put(src.path)
        }
      }
      colour.put("luts", paths)
      out.put("colour", colour)
    }
    return out.toString()
  }
}
