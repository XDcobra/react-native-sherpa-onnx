package com.sherpaonnx.pcm

import java.util.concurrent.ConcurrentHashMap

internal class PcmPlayerRegistry {
  private val sessions = ConcurrentHashMap<String, PcmPlayerSession>()

  operator fun get(playerId: String): PcmPlayerSession? = sessions[playerId]

  /** Registers the session and returns the one it replaced under the same id, if any. */
  fun put(session: PcmPlayerSession): PcmPlayerSession? = sessions.put(session.playerId, session)

  fun remove(playerId: String): PcmPlayerSession? = sessions.remove(playerId)

  /** Removes only if the map currently holds exactly [session]. */
  fun remove(playerId: String, session: PcmPlayerSession): Boolean = sessions.remove(playerId, session)

  fun snapshotSessions(): List<PcmPlayerSession> = sessions.values.toList()

  fun destroyAll() {
    sessions.values.forEach { it.destroy() }
    sessions.clear()
  }
}
