package me.magnum.melonds.ui.emulator.input

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.widget.AdapterView
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.Spinner
import android.widget.TextView
import androidx.appcompat.app.AlertDialog
import kotlin.math.roundToInt

internal class ControllerTouchEditor(
    private val context: Context,
    private val profile: ControllerTouchProfile,
) {
    fun show(preview: Bitmap?, onClose: () -> Unit) {
        var area = profile.area
        val bindings = profile.bindings.toMutableMap()
        var selected: TouchAction? = null
        var awaitingKey = false
        val density = context.resources.displayMetrics.density
        val content = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            val padding = (18 * density).roundToInt()
            setPadding(padding, 0, padding, padding)
        }
        val selector = Spinner(context).apply {
            adapter = ArrayAdapter(context, android.R.layout.simple_spinner_dropdown_item,
                listOf("Right-stick aim area") + TouchAction.entries.map { it.label })
            content.addView(this)
        }
        val panel = TouchPreview(context, preview) { x, y ->
            val action = selected
            if (action == null) {
                area = area.placedAt(x, y)
            } else {
                val old = bindings.getValue(action)
                bindings[action] = old.copy(x = x, y = y)
            }
        }
        content.addView(panel, LinearLayout.LayoutParams(-1, (166 * density).roundToInt()))
        val widthLabel = TextView(context).also { content.addView(it) }
        val width = SeekBar(context).also { content.addView(it) }
        val heightLabel = TextView(context).also { content.addView(it) }
        val height = SeekBar(context).also { content.addView(it) }
        val bind = Button(context).also { content.addView(it) }
        val clear = Button(context).apply { text = "Clear binding"; content.addView(this) }
        fun refresh() {
            val action = selected
            val editingAim = action == null
            for (view in listOf(widthLabel, width, heightLabel, height)) view.visibility = if (editingAim) View.VISIBLE else View.GONE
            bind.visibility = if (editingAim) View.GONE else View.VISIBLE
            clear.visibility = bind.visibility
            width.max = minOf(area.x, 255 - area.x) - 4
            height.max = minOf(area.y, 191 - area.y) - 4
            width.progress = area.width - 4
            height.progress = area.height - 4
            widthLabel.text = "Horizontal range: ${area.width * 2} DS pixels"
            heightLabel.text = "Vertical range: ${area.height * 2} DS pixels"
            if (action != null) {
                val key = bindings.getValue(action).key
                bind.text = when {
                    awaitingKey -> "Press a controller button"
                    key == KeyEvent.KEYCODE_UNKNOWN -> "Bind controller button"
                    else -> KeyEvent.keyCodeToString(key).removePrefix("KEYCODE_")
                }
            }
            panel.update(area, action?.let { bindings[it] })
        }
        panel.onPlacementChanged = ::refresh
        selector.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
            override fun onNothingSelected(parent: AdapterView<*>) = Unit
            override fun onItemSelected(parent: AdapterView<*>, view: View?, pos: Int, id: Long) {
                selected = TouchAction.entries.getOrNull(pos - 1)
                awaitingKey = false
                refresh()
            }
        }
        fun onSeekBarChanged(change: (Int) -> Unit) = object : SeekBar.OnSeekBarChangeListener {
            override fun onStartTrackingTouch(bar: SeekBar) = Unit
            override fun onStopTrackingTouch(bar: SeekBar) = Unit
            override fun onProgressChanged(bar: SeekBar, progress: Int, fromUser: Boolean) {
                if (fromUser) {
                    change(progress + 4)
                    refresh()
                }
            }
        }
        width.setOnSeekBarChangeListener(onSeekBarChanged { area = area.copy(width = it) })
        height.setOnSeekBarChangeListener(onSeekBarChanged { area = area.copy(height = it) })
        bind.setOnClickListener { awaitingKey = true; refresh() }
        clear.setOnClickListener {
            selected?.let { bindings[it] = bindings.getValue(it).copy(key = KeyEvent.KEYCODE_UNKNOWN) }
            awaitingKey = false
            refresh()
        }
        refresh()
        val dialog = AlertDialog.Builder(context)
            .setTitle("Controller touch mapping")
            .setView(ScrollView(context).apply { addView(content) })
            .setNegativeButton(android.R.string.cancel, null)
            .setPositiveButton(android.R.string.ok) { _, _ ->
                profile.area = area
                profile.bindings.putAll(bindings)
                profile.save()
            }
            .setOnDismissListener { onClose() }
            .create()
        dialog.setOnKeyListener { _, key, event ->
            val action = selected
            if (!awaitingKey || action == null || !KeyEvent.isGamepadButton(key)) {
                false
            } else {
                if (event.action == KeyEvent.ACTION_UP) {
                    bindings.replaceAll { _, old ->
                        if (old.key == key) old.copy(key = KeyEvent.KEYCODE_UNKNOWN) else old
                    }
                    bindings[action] = bindings.getValue(action).copy(key = key)
                    awaitingKey = false
                    refresh()
                }
                true
            }
        }
        dialog.show()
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
