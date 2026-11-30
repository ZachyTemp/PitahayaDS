package me.magnum.melonds.ui.emulator.input

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.text.InputFilter
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView
import androidx.appcompat.app.AlertDialog
import androidx.core.widget.doAfterTextChanged
import kotlin.math.roundToInt

internal class ControllerTouchEditor(
    private val context: Context,
    private val profile: ControllerTouchProfile,
) {
    fun show(preview: Bitmap?, onClose: () -> Unit) {
        var aim = profile.aim
        val bindings = profile.bindings.toMutableList()
        val content = column()
        val rows = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
        content.addView(rows)

        fun refresh() {
            rows.removeAllViews()
            if (aim == null && bindings.isEmpty()) {
                rows.addView(TextView(context).apply { text = "No bindings for this game" })
            }
            val currentAim = aim
            if (currentAim == null) {
                rows.addView(button("Add right-stick aim") {
                    editAim(preview, null) { aim = it; refresh() }
                })
            } else {
                rows.addView(button("Right-stick aim") {
                    editAim(preview, currentAim) { aim = it; refresh() }
                })
            }
            for ((index, action) in bindings.withIndex()) {
                rows.addView(button("${action.label} · ${keyLabel(action.key)}") {
                    editAction(preview, action) { updated ->
                        if (updated == null) {
                            bindings.removeAt(index)
                        } else {
                            releaseDuplicateKey(bindings, updated.key, index)
                            bindings[index] = updated
                        }
                        refresh()
                    }
                })
            }
        }

        content.addView(button("Add action") {
            editAction(preview, null) { action ->
                if (action != null) {
                    releaseDuplicateKey(bindings, action.key)
                    bindings.add(action)
                    refresh()
                }
            }
        })
        refresh()
        AlertDialog.Builder(context)
            .setTitle("Controller touch mapping")
            .setView(scroll(content))
            .setNegativeButton(android.R.string.cancel, null)
            .setPositiveButton("Save") { _, _ -> profile.save(aim, bindings) }
            .setOnDismissListener { onClose() }
            .show()
    }

    private fun editAim(preview: Bitmap?, existing: AimArea?, onSave: (AimArea?) -> Unit) {
        var aim = existing ?: AimArea(width = 45, height = 35, speedPercent = 200, shortSwipes = true)
        val content = column()
        val panel = TouchPreview(context, preview) { x, y -> aim = aim.placedAt(x, y) }
        content.addView(panel, LinearLayout.LayoutParams(-1, dp(170)))
        val widthLabel = TextView(context).also(content::addView)
        val width = SeekBar(context).also(content::addView)
        val heightLabel = TextView(context).also(content::addView)
        val height = SeekBar(context).also(content::addView)
        val speedLabel = TextView(context).also(content::addView)
        val speed = SeekBar(context).also(content::addView)
        val shortSwipes = CheckBox(context).apply {
            text = "Short swipes from center"
            isChecked = aim.shortSwipes
            setOnCheckedChangeListener { _, enabled -> aim = aim.copy(shortSwipes = enabled) }
        }
        content.addView(shortSwipes)
        fun refresh() {
            width.max = minOf(aim.x, 255 - aim.x) - 4
            height.max = minOf(aim.y, 191 - aim.y) - 4
            width.progress = aim.width - 4
            height.progress = aim.height - 4
            speed.max = 15
            speed.progress = aim.speedPercent / 25 - 1
            widthLabel.text = "Horizontal range · ${aim.width * 2} DS pixels"
            heightLabel.text = "Vertical range · ${aim.height * 2} DS pixels"
            speedLabel.text = "Sensitivity · ${aim.speedPercent}%"
            panel.update(aim, null)
        }
        panel.onPlacementChanged = ::refresh
        width.onUserChange { aim = aim.copy(width = it + 4); refresh() }
        height.onUserChange { aim = aim.copy(height = it + 4); refresh() }
        speed.onUserChange { aim = aim.copy(speedPercent = (it + 1) * 25); refresh() }
        refresh()
        AlertDialog.Builder(context)
            .setTitle("Right-stick aim")
            .setView(scroll(content))
            .setNegativeButton(android.R.string.cancel, null)
            .setPositiveButton("Save") { _, _ -> onSave(aim) }
            .apply { if (existing != null) setNeutralButton("Remove") { _, _ -> onSave(null) } }
            .show()
    }

    private fun editAction(preview: Bitmap?, existing: TouchBinding?, onSave: (TouchBinding?) -> Unit) {
        var action = existing ?: TouchBinding("")
        var hasPoint = existing != null
        var awaitingKey = false
        val content = column()
        val name = EditText(context).apply {
            hint = "Action name (e.g. Reload)"
            setSingleLine()
            filters = arrayOf(InputFilter.LengthFilter(60))
            setText(action.label)
        }
        content.addView(name)
        val panel = TouchPreview(context, preview) { x, y ->
            hasPoint = true
            action = action.copy(x = x, y = y)
        }
        content.addView(panel, LinearLayout.LayoutParams(-1, dp(170)))
        val position = TextView(context).also(content::addView)
        val bind = Button(context).also(content::addView)
        val dialog = AlertDialog.Builder(context)
            .setTitle(if (existing == null) "Add action" else "Edit action")
            .setView(scroll(content))
            .setNegativeButton(android.R.string.cancel, null)
            .setPositiveButton("Save") { _, _ -> onSave(action.copy(label = name.text.toString().trim())) }
            .apply { if (existing != null) setNeutralButton("Remove") { _, _ -> onSave(null) } }
            .create()

        fun refresh() {
            panel.update(AimArea(), action)
            position.text = if (hasPoint) "Touch point · ${action.x}, ${action.y}" else "Tap the preview to place this action"
            bind.text = when {
                awaitingKey -> "Press a controller button"
                action.key == KeyEvent.KEYCODE_UNKNOWN -> "Bind controller button"
                else -> "Controller button · ${keyLabel(action.key)}"
            }
            dialog.getButton(AlertDialog.BUTTON_POSITIVE)?.isEnabled =
                name.text.isNotBlank() && hasPoint && action.key != KeyEvent.KEYCODE_UNKNOWN
        }
        panel.onPlacementChanged = ::refresh
        bind.setOnClickListener { awaitingKey = true; refresh() }
        name.doAfterTextChanged { refresh() }
        dialog.setOnKeyListener { _, key, event ->
            if (!awaitingKey || !event.isTouchMappingButton()) {
                false
            } else {
                if (event.action == KeyEvent.ACTION_UP) {
                    action = action.copy(key = key)
                    awaitingKey = false
                    refresh()
                }
                true
            }
        }
        dialog.setOnShowListener { refresh() }
        dialog.window?.setSoftInputMode(android.view.WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN)
        dialog.show()
    }

    private fun releaseDuplicateKey(bindings: MutableList<TouchBinding>, key: Int, except: Int = -1) {
        if (key == KeyEvent.KEYCODE_UNKNOWN) return
        for (index in bindings.indices) {
            if (index != except && bindings[index].key == key) {
                bindings[index] = bindings[index].copy(key = KeyEvent.KEYCODE_UNKNOWN)
            }
        }
    }

    private fun keyLabel(key: Int) =
        if (key == KeyEvent.KEYCODE_UNKNOWN) "Unbound" else KeyEvent.keyCodeToString(key).removePrefix("KEYCODE_")

    private fun column() = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        val padding = dp(18)
        setPadding(padding, 0, padding, padding)
    }

    private fun scroll(content: View) = ScrollView(context).apply { addView(content) }

    private fun button(label: String, onClick: () -> Unit) = Button(context).apply {
        text = label
        setOnClickListener { onClick() }
    }

    private fun dp(value: Int) = (value * context.resources.displayMetrics.density).roundToInt()

    private fun SeekBar.onUserChange(change: (Int) -> Unit) {
        setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onStartTrackingTouch(bar: SeekBar) = Unit
            override fun onStopTrackingTouch(bar: SeekBar) = Unit
            override fun onProgressChanged(bar: SeekBar, progress: Int, fromUser: Boolean) {
                if (fromUser) change(progress)
            }
        })
    }

    private class TouchPreview(
        context: Context,
        private val preview: Bitmap?,
        private val place: (Int, Int) -> Unit,
    ) : View(context) {
        private val imageBounds = RectF()
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
        private var area = AimArea()
        private var marker: TouchBinding? = null
        var onPlacementChanged: (() -> Unit)? = null

        fun update(area: AimArea, marker: TouchBinding?) {
            this.area = area
            this.marker = marker
            contentDescription = if (marker == null) "Tap to set the right-stick aim center" else "Tap to place the selected touch button"
            invalidate()
        }

        override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
            val scale = minOf(w / 256f, h / 192f)
            imageBounds.set((w - 256 * scale) / 2f, (h - 192 * scale) / 2f, (w + 256 * scale) / 2f, (h + 192 * scale) / 2f)
        }

        override fun onDraw(canvas: Canvas) {
            val saved = canvas.save()
            canvas.translate(imageBounds.left, imageBounds.top)
            canvas.scale(imageBounds.width() / 256f, imageBounds.height() / 192f)
            val dsBounds = RectF(0f, 0f, 256f, 192f)
            paint.style = Paint.Style.FILL
            paint.color = Color.DKGRAY
            canvas.drawRect(dsBounds, paint)
            preview?.let { canvas.drawBitmap(it, null, dsBounds, paint) }
            paint.color = Color.CYAN
            paint.style = Paint.Style.STROKE
            paint.strokeWidth = 1.5f
            val tap = marker
            if (tap == null) {
                canvas.drawRect((area.x - area.width).toFloat(), (area.y - area.height).toFloat(),
                    (area.x + area.width).toFloat(), (area.y + area.height).toFloat(), paint)
                canvas.drawCircle(area.x.toFloat(), area.y.toFloat(), 4f, paint)
            } else {
                canvas.drawCircle(tap.x.toFloat(), tap.y.toFloat(), 6f, paint)
            }
            canvas.restoreToCount(saved)
        }

        override fun onTouchEvent(event: MotionEvent): Boolean {
            if (event.action == MotionEvent.ACTION_UP && imageBounds.contains(event.x, event.y)) {
                val x = ((event.x - imageBounds.left) / imageBounds.width() * 256).toInt().coerceIn(0, 255)
                val y = ((event.y - imageBounds.top) / imageBounds.height() * 192).toInt().coerceIn(0, 191)
                place(x, y)
                onPlacementChanged?.invoke()
                performClick()
            }
            return true
        }

        override fun performClick(): Boolean = super.performClick()
    }
}
