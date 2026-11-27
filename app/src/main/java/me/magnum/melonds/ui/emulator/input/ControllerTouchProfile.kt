package me.magnum.melonds.ui.emulator.input

import android.content.Context
import android.net.Uri
import android.view.KeyEvent
import me.magnum.melonds.MelonEmulator
import org.json.JSONObject

internal data class AimArea(val x: Int = 128, val y: Int = 96, val width: Int = 81, val height: Int = 40) {
    fun placedAt(x: Int, y: Int): AimArea {
        val cx = x.coerceIn(4, 251)
        val cy = y.coerceIn(4, 187)
        return AimArea(cx, cy, width.coerceIn(4, minOf(cx, 255 - cx)), height.coerceIn(4, minOf(cy, 191 - cy)))
    }
}

internal enum class TouchAction(val label: String, val x: Int, val y: Int) {
    CROUCH("Crouch", 242, 116),
    JUMP("Jump", 242, 68),
    INTERACT("Interact", 128, 23),
    MAP("Map", 224, 15),
    ITEMS("Items", 36, 15),
    RESUME("Back / Resume", 224, 180),
    OPTIONS("Options", 36, 180),
}

internal data class TouchBinding(val x: Int, val y: Int, val key: Int = KeyEvent.KEYCODE_UNKNOWN)

internal class ControllerTouchProfile(context: Context) {
    private val preferences = context.getSharedPreferences("controller_touch_profiles", Context.MODE_PRIVATE)
    private var romUri: Uri? = null
    var area = AimArea()
    val bindings = mutableMapOf<TouchAction, TouchBinding>()
    // Match key-up even if the game was paused after the key-down.
    private val pressed = mutableSetOf<Pair<Int, Int>>()

    fun selectRom(uri: Uri?) {
        if (uri == romUri) return
        romUri = uri
        val data = uri?.let { preferences.getString(it.toString(), null) }
            ?.let { runCatching { JSONObject(it) }.getOrNull() } ?: JSONObject()
        val aim = data.optJSONObject("aim")
        area = if (aim == null) AimArea() else AimArea(
            width = aim.optInt("w", 81), height = aim.optInt("h", 40),
        ).placedAt(aim.optInt("x", 128), aim.optInt("y", 96))
        bindings.clear()
        val taps = data.optJSONObject("taps")
        for (action in TouchAction.entries) {
            val tap = taps?.optJSONObject(action.name)
            bindings[action] = TouchBinding(
                tap?.optInt("x", action.x)?.coerceIn(0, 255) ?: action.x,
                tap?.optInt("y", action.y)?.coerceIn(0, 191) ?: action.y,
                tap?.optInt("key", KeyEvent.KEYCODE_UNKNOWN) ?: KeyEvent.KEYCODE_UNKNOWN,
            )
        }
        applyAim()
    }

    fun save() {
        val key = romUri?.toString() ?: return
        val aim = JSONObject().put("x", area.x).put("y", area.y).put("w", area.width).put("h", area.height)
        val actions = JSONObject()
        for ((action, tap) in bindings) {
            actions.put(action.name, JSONObject().put("x", tap.x).put("y", tap.y).put("key", tap.key))
        }
        preferences.edit().putString(key, JSONObject().put("aim", aim).put("taps", actions).toString()).apply()
        applyAim()
    }

    private fun applyAim() = MelonEmulator.setAimArea(area.x, area.y, area.width, area.height)

    fun handleKey(event: KeyEvent, enabled: Boolean): Boolean {
        val press = event.deviceId to event.keyCode
        if (event.action == KeyEvent.ACTION_UP) return pressed.remove(press)
        if (!enabled || event.action != KeyEvent.ACTION_DOWN || !KeyEvent.isGamepadButton(event.keyCode)) return false
        val tap = bindings.values.firstOrNull { it.key == event.keyCode } ?: return false
        if (pressed.add(press) && event.repeatCount == 0) MelonEmulator.tapControllerTouchPoint(tap.x, tap.y)
        return true
    }

    fun clearPressed() = pressed.clear()
}
