package me.magnum.melonds.ui.multiplayer

import androidx.annotation.Keep

@Keep
internal object MultiplayerNative {
    const val PORT = 7064

    external fun host(bindAddress: String, port: Int, playerName: String, proofs: String = ""): Boolean
    external fun join(address: String, port: Int, playerName: String, proofs: String = ""): Boolean
    external fun joinLocal(address: String, port: Int, playerName: String): Boolean
    external fun usesNetSync(): Boolean
    external fun stop()
    external fun peers(): Array<String>
    external fun isConnected(): Boolean
    external fun localPlayerId(): Int

    external fun prepareInternet(bindAddress: String, localPort: Int, stunServer: String, stunPort: Int): String?
    external fun hostPrepared(playerName: String, proofs: String = ""): Boolean
    external fun punchInternet(address: String, port: Int): Boolean
    external fun joinPrepared(address: String, port: Int, playerName: String, proofs: String = ""): Boolean
}
