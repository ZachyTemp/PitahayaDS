package me.magnum.melonds.ui.multiplayer

import android.content.ClipData
import android.content.ClipboardManager
import android.net.Uri
import android.net.wifi.WifiManager
import android.os.Build
import android.text.InputFilter
import android.text.InputType
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.Toast
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import me.magnum.melonds.multiplayer.lobby.OnlineRoom
import me.magnum.melonds.multiplayer.lobby.OnlineRoomClient
import java.io.Closeable
import java.io.IOException
import java.net.Inet4Address
import java.net.NetworkInterface

internal class MultiplayerDialog(
    private val activity: AppCompatActivity,
    private val scope: CoroutineScope,
    private val resumeGame: (restartForMultiplayer: Boolean) -> Unit,
) : Closeable {
    private val online by lazy { OnlineRoomClient() }
    private var hostedRoom: OnlineRoom? = null
    private var onlinePoll: Job? = null
    private var watchOnlineConnection: Job? = null
    private var wifiLatencyLock: WifiManager.WifiLock? = null
    private var discoveryLock: WifiManager.MulticastLock? = null
    private var operation: Job? = null
    private var dialog: AlertDialog? = null
    private var game: Uri? = null
    private var roomDetails: String? = null
    private var copyValue: String? = null
    private var guestRestartDone = false
    private var roomMenu: () -> Unit = ::show
    private var disposed = false
    private var paused = false

    fun selectGame(uri: Uri?) {
        if (uri == game) return
        if (game != null) {
            stopSession()
            dialog?.dismiss()
            if (paused) resume()
        }
        game = uri
    }

    fun show() {
        if (disposed) return
        paused = true
        if (MultiplayerNative.isConnected()) {
            showConnected()
        } else if (operation?.isActive == true) {
            waiting("Waiting for the other player…", roomMenu)
        } else {
            options("Multiplayer", listOf("Same Wi-Fi or hotspot", "Online room"), "Exit", { resume() }) { index ->
                when (index) {
                    0 -> showLocal()
                    1 -> showOnline()
                }
            }
        }
    }

    private fun showLocal() {
        options("Same Wi-Fi or hotspot", listOf("Host room", "Join by IP address"), "Back", ::show) { index ->
            if (index == 0) {
                begin("Opening the local room…", ::showLocal) {
                    requestLowLatencyWifi()
                    val addresses = withContext(Dispatchers.IO) {
                        localIPv4Addresses().ifEmpty { throw IOException("Connect to Wi-Fi or enable your hotspot first.") }
                    }
                    if (!withContext(Dispatchers.IO) { MultiplayerNative.host("0.0.0.0", MultiplayerNative.PORT, "Host", "NetSync:") }) {
                        throw IOException("Couldn’t open the local multiplayer port.")
                    }
                    val addressesText = addresses.joinToString("\n")
                    ready("Host addresses\n$addressesText", addresses.first())
                }
            } else {
                prompt("Join local room", "Enter the host’s IP address. Both devices should be on the same Wi-Fi network or hotspot.",
                    "Host IP address", 15, "Connect", ::showLocal) { text ->
                    val address = ipv4(text)
                    if (address == null) {
                        problem("Enter a valid IPv4 address.", ::showLocal)
                    } else {
                        begin("Connecting to $address…", ::showLocal) {
                            requestLowLatencyWifi()
                            if (!withContext(Dispatchers.IO) { MultiplayerNative.join(address, MultiplayerNative.PORT, "Guest", "NetSync:") }) {
                                throw IOException("Couldn’t reach the host. Check the IP address and leave the host’s room open while joining.")
                            }
                            ready("Connected to $address")
                        }
                    }
                }
            }
        }
    }

    private fun showOnline() {
        options("Online multiplayer", listOf("Host online room", "Join by room code"), "Back", ::show) { index ->
            when (index) {
                0 -> begin("Finding your internet address…", ::showOnline) {
                    requestLowLatencyWifi()
                    requestWifiDiscovery()
                    val endpoint = prepareInternet()
                    val room = online.create(endpoint.first, endpoint.second)
                    hostedRoom = room
                    if (!withContext(Dispatchers.IO) { MultiplayerNative.hostPrepared("Host", online.proofs(room)) }) {
                        throw IOException("Couldn’t open the online game socket.")
                    }
                    pollForGuest(room)
                    ready("Room code ${room.code}", room.code)
                }
                1 -> prompt("Join online room", "Enter the code from the host.", "Room code", 15, "Connect", ::showOnline) { text ->
                    val code = online.parseCode(text)
                    if (code == null) {
                        problem("Enter the six-letter room word from the host.", ::showOnline)
                    } else {
                        begin("Connecting to online room…", ::showOnline) {
                            requestLowLatencyWifi()
                            requestWifiDiscovery()
                            val endpoint = withContext(Dispatchers.IO) {
                                publicEndpoint(MultiplayerNative.prepareInternet("0.0.0.0", 0, STUN_SERVER, STUN_PORT))
                            }
                            val room = online.join(code, endpoint?.first, endpoint?.second)
                            val connected = if (endpoint == null) {
                                withContext(Dispatchers.IO) { MultiplayerNative.join(room.address, room.port, "Guest", online.proofs(room)) }
                            } else {
                                withContext(Dispatchers.IO) { MultiplayerNative.joinPrepared(room.address, room.port, "Guest", online.proofs(room)) }
                            }
                            if (!connected) throw IOException("The room code worked, but the devices couldn’t reach each other. If they’re on the same Wi-Fi or hotspot, use Same Wi-Fi or hotspot.")
                            ready("Room code ${room.code}", room.code)
                        }
                    }
                }
            }
        }
    }

    private suspend fun prepareInternet(): Pair<String, Int> {
        val endpoint = withContext(Dispatchers.IO) {
            MultiplayerNative.prepareInternet("0.0.0.0", MultiplayerNative.PORT, STUN_SERVER, STUN_PORT)
                ?: MultiplayerNative.prepareInternet("0.0.0.0", 0, STUN_SERVER, STUN_PORT)
        }
        return publicEndpoint(endpoint)
            ?: throw IOException("Couldn’t find an internet address for this connection.")
    }

    private fun publicEndpoint(value: String?): Pair<String, Int>? {
        val parts = value?.split(':') ?: return null
        if (parts.size != 2) return null
        val address = ipv4(parts[0]) ?: return null
        val port = parts[1].toIntOrNull()?.takeIf { it in 1..65535 } ?: return null
        return address to port
    }

    private fun pollForGuest(room: OnlineRoom) {
        onlinePoll = scope.launch {
            while (System.currentTimeMillis() < room.expiresAtMillis && MultiplayerNative.isConnected()) {
                try {
                    if (MultiplayerNative.peers().size == 1) {
                        online.pollGuest(room)?.let { peer ->
                            withContext(Dispatchers.IO) {
                                MultiplayerNative.punchInternet(peer.address, peer.port)
                            }
                        }
                    }
                } catch (e: IOException) {
                    // The next poll can recover from a temporary lobby outage.
                }
                delay(1000)
            }
        }
    }

    private fun begin(message: String, back: () -> Unit, task: suspend () -> Unit) {
        roomMenu = back
        waiting(message, back)
        operation = scope.launch {
            try {
                task()
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                stopSession(cancelOperation = false)
                val message = e.localizedMessage ?: "Couldn’t connect to the room."
                if (paused && !disposed) problem(message, back)
                else if (!disposed) Toast.makeText(activity, message, Toast.LENGTH_LONG).show()
            }
        }
    }

    private fun ready(details: String, copy: String? = null) {
        if (disposed) return
        roomDetails = details
        copyValue = copy
        if (wifiLatencyLock != null || discoveryLock != null) {
            watchOnlineConnection = scope.launch {
                while (MultiplayerNative.isConnected()) delay(1000)
                releaseLowLatencyWifi()
            }
        }
        showConnected()
    }

    private fun showConnected() {
        val peers = MultiplayerNative.peers()
        val detail = roomDetails ?: "Local multiplayer room"
        val needsRestart = !guestRestartDone
        val back = { stopSession(); roomMenu() }
        val message = buildString {
            append(detail)
            if (peers.isNotEmpty()) append("\n\nPlayers · ${peers.size}")
            if (needsRestart) {
                append("\n\nOpen the same ROM on both devices, then start NetSync on each. Each player uses a temporary copy of their own save.")
            } else {
                append("\n\nContinue, then open multiplayer inside the DS game.")
            }
        }
        present(AlertDialog.Builder(activity)
            .setTitle("Multiplayer room")
            .setMessage(message)
            .setPositiveButton(if (needsRestart) "Start NetSync" else "Continue") { _, _ ->
                if (needsRestart) guestRestartDone = true
                resume(needsRestart)
            }
            .setNegativeButton("Back") { _, _ -> back() }
            .apply { if (copyValue != null) setNeutralButton("Copy", null) }
            .setOnCancelListener { back() }
            .create()).apply {
            if (needsRestart && peers.size < 2) {
                val roomDialog = this
                getButton(AlertDialog.BUTTON_POSITIVE).isEnabled = false
                scope.launch {
                    while (roomDialog.isShowing && MultiplayerNative.isConnected()) {
                        delay(250)
                        if (roomDialog.isShowing && MultiplayerNative.peers().size == 2) {
                            showConnected()
                            break
                        }
                    }
                }
            }
            copyValue?.let { value ->
                getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener {
                    activity.getSystemService(ClipboardManager::class.java)
                        ?.setPrimaryClip(ClipData.newPlainText("Multiplayer", value))
                    Toast.makeText(activity, "Copied", Toast.LENGTH_SHORT).show()
                }
            }
        }
    }

    private fun options(title: String, options: List<String>, backLabel: String, back: () -> Unit, selected: (Int) -> Unit) {
        present(AlertDialog.Builder(activity)
            .setTitle(title)
            .setItems(options.toTypedArray()) { _, index -> selected(index) }
            .setNegativeButton(backLabel) { _, _ -> back() }
            .setOnCancelListener { back() }
            .create())
    }

    private fun prompt(title: String, description: String, hint: String, max: Int, confirm: String, back: () -> Unit, chosen: (String) -> Unit) {
        val container = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            val padding = (24 * resources.displayMetrics.density).toInt()
            setPadding(padding, 0, padding, 0)
        }
        val text = EditText(activity).apply {
            this.hint = hint
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            setSingleLine()
            filters = arrayOf(InputFilter.LengthFilter(max))
        }
        container.addView(text)
        present(AlertDialog.Builder(activity)
            .setTitle(title)
            .setMessage(description)
            .setView(container)
            .setPositiveButton(confirm) { _, _ -> chosen(text.text.toString().trim()) }
            .setNegativeButton("Back") { _, _ -> back() }
            .setOnCancelListener { back() }
            .create())
    }

    private fun waiting(message: String, back: () -> Unit) {
        present(AlertDialog.Builder(activity)
            .setTitle("Multiplayer")
            .setMessage(message)
            .setNegativeButton("Back") { _, _ -> stopSession(); back() }
            .setOnCancelListener { stopSession(); back() }
            .create())
    }

    private fun problem(message: String, back: () -> Unit) {
        present(AlertDialog.Builder(activity)
            .setTitle("Multiplayer")
            .setMessage(message)
            .setPositiveButton("Back") { _, _ -> back() }
            .setOnCancelListener { back() }
            .create())
    }

    private fun present(next: AlertDialog): AlertDialog {
        dialog?.dismiss()
        dialog = next
        if (!disposed && !activity.isFinishing) next.show()
        return next
    }

    private fun resume(restartForMultiplayer: Boolean = false) {
        if (!paused) return
        paused = false
        resumeGame(restartForMultiplayer)
    }

    private fun requestLowLatencyWifi() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q || wifiLatencyLock != null) return
        val manager = activity.applicationContext.getSystemService(WifiManager::class.java) ?: return
        try {
            wifiLatencyLock = manager.createWifiLock(WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "PitahayaDS:NetSync")
                .apply { acquire() }
        } catch (error: SecurityException) {
            android.util.Log.w("PitahayaDS", "Low-latency Wi-Fi unavailable", error)
        }
    }

    private fun requestWifiDiscovery() {
        if (discoveryLock != null) return
        val manager = activity.applicationContext.getSystemService(WifiManager::class.java) ?: return
        try {
            discoveryLock = manager.createMulticastLock("PitahayaDS:RoomDiscovery").apply { acquire() }
        } catch (error: SecurityException) {
            android.util.Log.w("PitahayaDS", "Wi-Fi discovery lock unavailable", error)
        }
    }

    private fun releaseLowLatencyWifi() {
        discoveryLock?.release()
        discoveryLock = null
        wifiLatencyLock?.release()
        wifiLatencyLock = null
    }

    private fun stopSession(cancelOperation: Boolean = true) {
        watchOnlineConnection?.cancel()
        watchOnlineConnection = null
        releaseLowLatencyWifi()
        if (cancelOperation) operation?.cancel()
        operation = null
        onlinePoll?.cancel()
        onlinePoll = null
        MultiplayerNative.stop()
        hostedRoom?.let { room ->
            scope.launch(Dispatchers.IO) { runCatching { online.close(room) } }
        }
        hostedRoom = null
        roomDetails = null
        copyValue = null
        guestRestartDone = false
    }

    override fun close() {
        if (disposed) return
        disposed = true
        stopSession()
        dialog?.dismiss()
    }

    private fun localIPv4Addresses(): List<String> = NetworkInterface.getNetworkInterfaces()?.toList().orEmpty()
        .filter { it.isUp && !it.isLoopback }
        .sortedBy { if (it.name.startsWith("ap") || it.name.contains("wlan")) 0 else 1 }
        .flatMap { it.inetAddresses.toList() }
        .filterIsInstance<Inet4Address>()
        .filter { !it.isLoopbackAddress && !it.isLinkLocalAddress }
        .mapNotNull { it.hostAddress }
        .distinct()

    private fun ipv4(raw: String): String? {
        val parts = raw.split('.')
        if (parts.size != 4) return null
        val numbers = parts.map { it.toIntOrNull()?.takeIf { value -> value in 0..255 } ?: return null }
        return numbers.joinToString(".").takeUnless { it == "0.0.0.0" || it == "255.255.255.255" }
    }

    private companion object {
        const val STUN_SERVER = "stun.l.google.com"
        const val STUN_PORT = 19302
    }
}
