package me.magnum.melonds.ui.emulator.input

import android.content.Context
import android.net.Uri
import android.view.InputDevice
import android.view.KeyEvent
import me.magnum.melonds.MelonEmulator
import org.json.JSONArray
import org.json.JSONObject

internal data class AimArea(
    val x: Int = 128,
    val y: Int = 96,
    val width: Int = 81,
    val height: Int = 40,
    val speedPercent: Int = 100,
    val shortSwipes: Boolean = false,
) {
    fun placedAt(x: Int, y: Int): AimArea {
        val cx = x.coerceIn(4, 251)
        val cy = y.coerceIn(4, 187)
        return copy(
            x = cx, y = cy,
            width = width.coerceIn(4, minOf(cx, 255 - cx)),
            height = height.coerceIn(4, minOf(cy, 191 - cy)),
        )
    }
}

internal data class TouchBinding(
    val label: String,
    val x: Int = 128,
    val y: Int = 96,
    val key: Int = KeyEvent.KEYCODE_UNKNOWN,
)

internal fun KeyEvent.isTouchMappingButton(): Boolean =
    KeyEvent.isGamepadButton(keyCode) ||
        (isFromSource(InputDevice.SOURCE_DPAD) && keyCode in KeyEvent.KEYCODE_DPAD_UP..KeyEvent.KEYCODE_DPAD_CENTER)

internal class ControllerTouchProfile(context: Context) {
    private val preferences = context.getSharedPreferences("controller_touch_profiles", Context.MODE_PRIVATE)
    private var romUri: Uri? = null
    var aim: AimArea? = null
        private set
    var bindings: List<TouchBinding> = emptyList()
        private set
    // Match key-up even if the game was paused after the key-down.
    private val pressed = mutableSetOf<Pair<Int, Int>>()

    fun selectRom(uri: Uri?, legacyAimEnabled: Boolean) {
        if (uri == romUri) return
        romUri = uri
        clearPressed()
        val data = uri?.let { preferences.getString(it.toString(), null) }
            ?.let { runCatching { JSONObject(it) }.getOrNull() } ?: JSONObject()
        val savedAim = data.optJSONObject("aim")
        val currentFormat = data.optInt("version") >= 2
        aim = when {
            currentFormat -> savedAim?.let(::readAim)
            legacyAimEnabled -> savedAim?.let(::readAim) ?: AimArea()
            else -> null
        }
        bindings = if (currentFormat) {
            val actions = data.optJSONArray("actions") ?: JSONArray()
            (0 until actions.length()).mapNotNull { index ->
                actions.optJSONObject(index)?.let { readBinding(it, it.optString("label")) }
            }
        } else {
            val taps = data.optJSONObject("taps")
            legacyLabels.mapNotNull { (id, label) ->
                val tap = taps?.optJSONObject(id) ?: return@mapNotNull null
                readBinding(tap, label)?.takeIf { it.key != KeyEvent.KEYCODE_UNKNOWN }
            }
        }
        applyAim()
    }

    fun save(aim: AimArea?, bindings: List<TouchBinding>) {
        val key = romUri?.toString() ?: return
        this.aim = aim
        this.bindings = bindings.toList()
        val actions = JSONArray()
        for (tap in bindings) {
            actions.put(JSONObject().put("label", tap.label).put("x", tap.x).put("y", tap.y).put("key", tap.key))
        }
        val data = JSONObject().put("version", 2).put("actions", actions)
        if (aim != null) {
            data.put("aim", JSONObject().put("x", aim.x).put("y", aim.y).put("w", aim.width)
                .put("h", aim.height).put("speed", aim.speedPercent).put("shortSwipes", aim.shortSwipes))
        }
        preferences.edit().putString(key, data.toString()).apply()
        applyAim()
    }

    private fun applyAim() {
        MelonEmulator.setRightStickAim(0f, 0f)
        aim?.let {
            MelonEmulator.setAimArea(it.x, it.y, it.width, it.height, it.speedPercent / 100f, it.shortSwipes)
        }
    }

    fun handleKey(event: KeyEvent, enabled: Boolean): Boolean {
        val press = event.deviceId to event.keyCode
        if (event.action == KeyEvent.ACTION_UP) return pressed.remove(press)
        if (!enabled || event.action != KeyEvent.ACTION_DOWN || !event.isTouchMappingButton()) return false
        val tap = bindings.firstOrNull { it.key != KeyEvent.KEYCODE_UNKNOWN && it.key == event.keyCode } ?: return false
        if (pressed.add(press) && event.repeatCount == 0) MelonEmulator.tapControllerTouchPoint(tap.x, tap.y)
        return true
    }

    fun clearPressed() = pressed.clear()

    private fun readAim(aim: JSONObject) = AimArea(
        width = aim.optInt("w", 81),
        height = aim.optInt("h", 40),
        speedPercent = aim.optInt("speed", 100).coerceIn(25, 400),
        shortSwipes = aim.optBoolean("shortSwipes"),
    ).placedAt(aim.optInt("x", 128), aim.optInt("y", 96))

    private fun readBinding(tap: JSONObject, label: String): TouchBinding? {
        val name = label.trim().takeIf { it.isNotEmpty() } ?: return null
        return TouchBinding(
            name, tap.optInt("x", 128).coerceIn(0, 255), tap.optInt("y", 96).coerceIn(0, 191),
            tap.optInt("key", KeyEvent.KEYCODE_UNKNOWN),
        )
    }

    private companion object {
        // Labels for already assigned bindings from the former fixed-slot editor.
        val legacyLabels = mapOf(
            "CROUCH" to "Crouch", "JUMP" to "Jump", "INTERACT" to "Interact", "MAP" to "Map",
            "ITEMS" to "Items", "RESUME" to "Back / Resume", "OPTIONS" to "Options",
        )
    }
}
