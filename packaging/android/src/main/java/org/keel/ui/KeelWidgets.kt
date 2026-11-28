package org.keel.ui

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Matrix
import android.os.Build
import android.text.Editable
import android.text.TextWatcher
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputConnectionWrapper
import android.widget.EditText
import android.widget.HorizontalScrollView
import android.widget.ScrollView
import kotlin.math.roundToInt

internal class PixelLayout(context: Context) : ViewGroup(context) {
    class Box(var left: Int = 0, var top: Int = 0, width: Int = 0, height: Int = 0) :
        LayoutParams(width, height)

    override fun generateDefaultLayoutParams() = Box()

    fun moveChild(child: View, before: View?) {
        val oldIndex = indexOfChild(child)
        val newIndex = if (before == null) childCount else indexOfChild(before)
        val adjusted = if (newIndex > oldIndex) newIndex - 1 else newIndex
        if (adjusted == oldIndex) return
        detachViewFromParent(oldIndex)
        attachViewToParent(child, adjusted, child.layoutParams)
        requestLayout()
        invalidate()
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        var width = 0
        var height = 0
        for (index in 0 until childCount) {
            val child = getChildAt(index)
            val box = child.layoutParams as Box
            child.measure(exact(box.width), exact(box.height))
            width = maxOf(width, box.left + box.width)
            height = maxOf(height, box.top + box.height)
        }
        setMeasuredDimension(resolveSize(width, widthMeasureSpec), resolveSize(height, heightMeasureSpec))
    }

    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        for (index in 0 until childCount) {
            val child = getChildAt(index)
            val box = child.layoutParams as Box
            child.layout(box.left, box.top, box.left + box.width, box.top + box.height)
        }
    }
}

internal fun exact(size: Int) = View.MeasureSpec.makeMeasureSpec(size, View.MeasureSpec.EXACTLY)

internal class KeelLabel(context: Context) : View(context) {
    var prepared: KeelTextMeasure.Prepared? = null
    var ink: Int? = null
    var inset: Float = 0f
    private var defaultInk = Color.BLACK

    init {
        val color = context.obtainStyledAttributes(intArrayOf(android.R.attr.textColorPrimary))
        defaultInk = color.getColor(0, Color.BLACK)
        color.recycle()
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_YES
    }

    override fun getAccessibilityClassName() = "android.widget.TextView"

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val layout = prepared?.layout ?: return
        canvas.save()
        canvas.translate(inset, inset)
        // Layouts are shared. Only the UI thread reads or writes the paint
        // after preparation, and each label supplies its own color.
        layout.paint.color = ink ?: defaultInk
        layout.draw(canvas)
        canvas.restore()
    }
}

internal class KeelEditText(context: Context, private val change: (String?) -> Unit) : EditText(context) {
    private var applying = false
    val marked: Boolean
        get() = BaseInputConnection.getComposingSpanStart(editableText) >= 0

    init {
        addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(text: Editable?) {
                if (!applying) change(text?.toString())
            }
        })
        setOnFocusChangeListener { _, _ -> change(null) }
    }

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection? {
        val connection = super.onCreateInputConnection(outAttrs) ?: return null
        return object : InputConnectionWrapper(connection, false) {
            override fun finishComposingText(): Boolean =
                super.finishComposingText().also { change(null) }

            override fun setComposingRegion(start: Int, end: Int): Boolean =
                super.setComposingRegion(start, end).also { change(null) }

            override fun setComposingText(text: CharSequence?, newCursorPosition: Int): Boolean =
                super.setComposingText(text, newCursorPosition).also { change(null) }

            override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean =
                super.commitText(text, newCursorPosition).also { change(null) }

            override fun endBatchEdit(): Boolean = super.endBatchEdit().also { change(null) }
        }
    }

    fun applyText(command: MountCommand.Text) {
        applying = true
        try {
            typeface = KeelTextMeasure.typeface(command.token)
            fontFeatureSettings = KeelTextMeasure.fontFeatures(command.token)
            setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, command.size.coerceAtLeast(1f))
            if (editableText.toString() != command.text) setText(command.text)
        } finally {
            applying = false
        }
    }
}

internal class PixelScroll(context: Context, val content: PixelLayout) : ScrollView(context) {
    private val horizontal = HorizontalScrollView(context)
    private var replaying = false
    private var targetX = 0
    private var targetY = 0
    private var stickyX = 0
    private var stickyY = 0

    init {
        isFillViewport = true
        horizontal.isFillViewport = true
        restoreContent()
        addView(horizontal, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT))
        horizontal.setOnScrollChangeListener { _, x, _, _, _ -> if (!replaying) stickyX = x }
        setOnScrollChangeListener { _, _, y, _, _ -> if (!replaying) stickyY = y }
    }

    fun restoreContent() {
        horizontal.addView(content, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT))
    }

    fun target(x: Float, y: Float, resync: Boolean) {
        val px = x.roundToInt().coerceAtLeast(0)
        val py = y.roundToInt().coerceAtLeast(0)
        if (resync || targetX != px) stickyX = px
        if (resync || targetY != py) stickyY = py
        targetX = px
        targetY = py
        if (!isLayoutRequested) restorePixels()
    }

    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        replaying = true
        try {
            super.onLayout(changed, left, top, right, bottom)
            restorePixels()
        } finally {
            replaying = false
        }
    }

    private fun restorePixels() {
        val previous = replaying
        replaying = true
        try {
            horizontal.scrollTo(stickyX, 0)
            scrollTo(0, stickyY)
        } finally {
            replaying = previous
        }
    }
}

internal fun View.applyAffine(values: FloatArray) {
    if (Build.VERSION.SDK_INT >= 29) {
        animationMatrix = Matrix().apply { setValues(values) }
    } else {
        // API 28 exposes individual transform properties.
        pivotX = 0f
        pivotY = 0f
        val a = values[0]
        val b = values[3]
        val scale = kotlin.math.hypot(a, b)
        scaleX = scale
        scaleY = if (scale == 0f) kotlin.math.hypot(values[1], values[4])
                 else (a * values[4] - b * values[1]) / scale
        rotation = Math.toDegrees(kotlin.math.atan2(b, a).toDouble()).toFloat()
        translationX = values[2]
        translationY = values[5]
    }
}
