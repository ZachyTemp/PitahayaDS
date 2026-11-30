package me.magnum.melonds.multiplayer.lobby

import com.google.gson.JsonObject
import com.google.gson.JsonParser
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URI
import java.security.MessageDigest
import java.security.SecureRandom
import java.util.Locale

internal data class PeerEndpoint(val address: String, val port: Int)

internal class OnlineRoom(
    val code: String,
    val address: String,
    val port: Int,
    val expiresAtMillis: Long,
    val token: String? = null,
    val peerKey: String? = null,
)

internal class OnlineRoomClient(
    private val service: String = "https://headless-peliwqvxflu-chiispiitas-140b.wix-site-host.com/api/room",
) {
    private val random = SecureRandom()
    private var lastGuest: Pair<String, String>? = null

    fun parseCode(value: String): String? =
        value.uppercase(Locale.ROOT).filterNot { it == '-' || it.isWhitespace() }.takeIf { CODE.matches(it) }

    fun proofs(room: OnlineRoom): String {
        val key = room.peerKey ?: room.code
        return "NetSync:" + digest("NetSync/host/$key").take(32) + digest("NetSync/guest/$key").take(32)
    }

    suspend fun create(address: String, port: Int): OnlineRoom {
        val token = token()
        return room(request("create", JsonObject().apply {
            addProperty("token", token)
            addProperty("wordCode", true)
            addProperty("address", address)
            addProperty("port", port)
        }), token)
    }

    suspend fun join(code: String, address: String?, port: Int?): OnlineRoom {
        val credential = lastGuest?.takeIf { it.first == code }?.second ?: token().also { lastGuest = code to it }
        return room(request("join", JsonObject().apply {
            addProperty("code", code)
            addProperty("token", credential)
            if (address != null && port != null) {
                addProperty("address", address)
                addProperty("port", port)
            }
        }))
    }

    suspend fun pollGuest(room: OnlineRoom): PeerEndpoint? {
        val peer = request("poll", hostBody(room))["peer"]
        return peer?.takeIf { it.isJsonObject }?.asJsonObject?.let(::endpoint)
    }

    suspend fun close(room: OnlineRoom) {
        request("close", hostBody(room))
    }

    private fun hostBody(room: OnlineRoom) = JsonObject().apply {
        addProperty("code", room.code)
        addProperty("token", requireNotNull(room.token))
    }

    private fun room(json: JsonObject, token: String? = null): OnlineRoom {
        val address = endpoint(json)
        val code = json["code"].asString
        if (!CODE.matches(code)) throw IOException("Invalid Wix room code.")
        val peerKey = json["peerKey"]?.asString
        if (code.length == 6 && (peerKey == null || !Regex("[a-f0-9]{64}").matches(peerKey)))
            throw IOException("Invalid room credential.")
        return OnlineRoom(code, address.address, address.port, json["expiresAtMillis"].asLong, token, peerKey)
    }

    private fun endpoint(json: JsonObject): PeerEndpoint {
        val address = json["address"].asString
        val port = json["port"].asInt
        val octets = address.split(".").mapNotNull { it.toIntOrNull()?.takeIf { n -> n in 0..255 } }
        if (octets.size != 4 || octets.joinToString(".") != address || port !in 1..65535) throw IOException("Invalid peer address.")
        val (a, b, c) = octets
        if (a == 0 || a == 10 || a == 127 || a >= 224 || a == 100 && b in 64..127 ||
            a == 169 && b == 254 || a == 172 && b in 16..31 ||
            a == 192 && (b == 168 || b == 0 && c in listOf(0, 2) || b == 88 && c == 99) ||
            a == 198 && (b in 18..19 || b == 51 && c == 100) || a == 203 && b == 0 && c == 113
        ) throw IOException("Expected a public IPv4 address.")
        return PeerEndpoint(address, port)
    }

    private fun token() = hex(ByteArray(32).also(random::nextBytes))
    private fun digest(value: String) = hex(MessageDigest.getInstance("SHA-256").digest(value.toByteArray(Charsets.US_ASCII)))
    private fun hex(bytes: ByteArray) = buildString(bytes.size * 2) {
        val alphabet = "0123456789abcdef"
        for (byte in bytes) {
            append(alphabet[(byte.toInt() and 255) ushr 4])
            append(alphabet[byte.toInt() and 15])
        }
    }

    private suspend fun request(action: String, body: JsonObject): JsonObject = withContext(Dispatchers.IO) {
        val connection = URI.create("${service.trimEnd('/')}/$action").toURL().openConnection() as HttpURLConnection
        try {
            connection.requestMethod = "POST"
            connection.instanceFollowRedirects = false
            connection.connectTimeout = 5000
            connection.readTimeout = 6500
            connection.doOutput = true
            connection.setRequestProperty("Content-Type", "application/json")
            val bytes = body.toString().toByteArray(Charsets.UTF_8)
            connection.setFixedLengthStreamingMode(bytes.size)
            connection.outputStream.use { it.write(bytes) }
            val status = connection.responseCode
            if (status != 200) throw IOException(when (status) {
                404 -> "Room expired or unavailable."
                409 -> "The room already has a guest."
                else -> "Wix room service unavailable (HTTP $status)."
            })
            val response = connection.inputStream.bufferedReader().use { input ->
                val limit = 4096
                val data = CharArray(limit + 1)
                var size = 0
                while (size <= limit) {
                    val count = input.read(data, size, data.size - size)
                    if (count == -1) break
                    size += count
                    if (size > limit) throw IOException("Wix room response too large.")
                }
                String(data, 0, size)
            }
            JsonParser.parseString(response).asJsonObject
        } catch (error: RuntimeException) {
            throw IOException("Invalid Wix room response.", error)
        } finally {
            connection.disconnect()
        }
    }

    private companion object {
        val CODE = Regex("[A-Z]{6}|[A-HJ-NP-Z2-9]{12}")
    }
}
