package com.xdcobra.sherpaonnxexample

import android.media.MediaExtractor
import android.media.MediaPlayer
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReactContextBaseJavaModule
import com.facebook.react.bridge.ReactMethod

/**
 * S4 readout: lists the tracks of a file the way the system player sees them
 * (MediaExtractor and MediaPlayer.getTrackInfo) and whether each subtitle
 * track can be selected. Example-app only; the SDK has no player of its own.
 */
class PlayerProbeModule(reactContext: ReactApplicationContext) :
  ReactContextBaseJavaModule(reactContext) {

  override fun getName(): String = "PlayerProbe"

  private fun typeName(type: Int): String = when (type) {
    MediaPlayer.TrackInfo.MEDIA_TRACK_TYPE_VIDEO -> "video"
    MediaPlayer.TrackInfo.MEDIA_TRACK_TYPE_AUDIO -> "audio"
    MediaPlayer.TrackInfo.MEDIA_TRACK_TYPE_TIMEDTEXT -> "timedtext"
    MediaPlayer.TrackInfo.MEDIA_TRACK_TYPE_SUBTITLE -> "subtitle"
    MediaPlayer.TrackInfo.MEDIA_TRACK_TYPE_METADATA -> "metadata"
    else -> "unknown"
  }

  @ReactMethod
  fun describeTracks(path: String, promise: Promise) {
    Thread {
      try {
        val out = Arguments.createMap()
        out.putString("player", "MediaPlayer + MediaExtractor")

        val extractorTracks = Arguments.createArray()
        val extractor = MediaExtractor()
        try {
          extractor.setDataSource(path)
          for (i in 0 until extractor.trackCount) {
            val f = extractor.getTrackFormat(i)
            val t = Arguments.createMap()
            t.putInt("index", i)
            t.putString("mime", f.getString("mime") ?: "")
            if (f.containsKey("language")) t.putString("language", f.getString("language"))
            extractorTracks.pushMap(t)
          }
        } finally {
          extractor.release()
        }
        out.putArray("extractorTracks", extractorTracks)

        val playerTracks = Arguments.createArray()
        val player = MediaPlayer()
        try {
          player.setDataSource(path)
          player.prepare()
          val infos = player.trackInfo
          for (i in infos.indices) {
            val info = infos[i]
            val t = Arguments.createMap()
            t.putInt("index", i)
            t.putString("type", typeName(info.trackType))
            t.putString("language", info.language ?: "")
            t.putString("mime", info.format?.getString("mime") ?: "")
            val text = info.trackType == MediaPlayer.TrackInfo.MEDIA_TRACK_TYPE_TIMEDTEXT ||
              info.trackType == MediaPlayer.TrackInfo.MEDIA_TRACK_TYPE_SUBTITLE
            if (text) {
              var selectable = false
              var error = ""
              try {
                player.selectTrack(i)
                selectable = player.getSelectedTrack(info.trackType) == i
                player.deselectTrack(i)
              } catch (e: Exception) {
                error = e.message ?: e.javaClass.simpleName
              }
              t.putBoolean("selectable", selectable)
              if (error.isNotEmpty()) t.putString("selectError", error)
            }
            playerTracks.pushMap(t)
          }
        } finally {
          player.release()
        }
        out.putArray("playerTracks", playerTracks)
        promise.resolve(out)
      } catch (e: Exception) {
        promise.reject("PLAYER_PROBE_ERROR", e.message ?: e.javaClass.simpleName, e)
      }
    }.start()
  }
}
