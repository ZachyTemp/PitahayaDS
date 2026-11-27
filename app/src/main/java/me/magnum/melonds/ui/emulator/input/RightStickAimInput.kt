package me.magnum.melonds.ui.emulator.input

import android.view.InputDevice
import android.view.MotionEvent
import me.magnum.melonds.MelonEmulator
import kotlin.math.hypot

internal class RightStickAimInput {
    private var activeDeviceId: Int? = null

    fun onMotionEvent(event: MotionEvent): Boolean {
        if (event.actionMasked != MotionEvent.ACTION_MOVE || !event.isFromSource(InputDevice.SOURCE_JOYSTICK)) {
            return false
        }
        val device = event.device ?: return false
        val axes = when {
            device.hasCenteredAxes(MotionEvent.AXIS_Z, MotionEvent.AXIS_RZ, event.source) -> Axes.Z_RZ
            device.hasCenteredAxes(MotionEvent.AXIS_RX, MotionEvent.AXIS_RY, event.source) -> Axes.RX_RY
            else -> return false
        }
        val x = event.getAxisValue(axes.x)
        val y = event.getAxisValue(axes.y)
        val magnitude = hypot(x, y)
        if (magnitude <= DEAD_ZONE) {
            if (activeDeviceId == device.id) stop()
        } else {
            val strength = (magnitude.coerceAtMost(1f) - DEAD_ZONE) / (1f - DEAD_ZONE)
            // A non-linear response preserves small corrections near the center.
            val scale = strength * (0.45f + 0.55f * strength) / magnitude
            activeDeviceId = device.id
            MelonEmulator.setRightStickAim(x * scale, y * scale)
        }
        return true
    }

    fun onControllersChanged(devices: List<InputDevice>) {
        val deviceId = activeDeviceId ?: return
        if (devices.none { it.id == deviceId }) stop()
    }

    fun stop() {
        if (activeDeviceId == null) return
        activeDeviceId = null
        MelonEmulator.setRightStickAim(0f, 0f)
    }

    private fun InputDevice.hasCenteredAxes(x: Int, y: Int, source: Int): Boolean {
        val horizontal = getMotionRange(x, source) ?: return false
        val vertical = getMotionRange(y, source) ?: return false
        return horizontal.min < 0 && horizontal.max > 0 && vertical.min < 0 && vertical.max > 0
    }

    private enum class Axes(val x: Int, val y: Int) {
        Z_RZ(MotionEvent.AXIS_Z, MotionEvent.AXIS_RZ),
        RX_RY(MotionEvent.AXIS_RX, MotionEvent.AXIS_RY),
    }

    private companion object {
        const val DEAD_ZONE = 0.19f
    }
}
