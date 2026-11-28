package org.keel.ui

import android.text.Editable
import android.view.inputmethod.BaseInputConnection
import android.widget.EditText
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import java.nio.ByteBuffer
import java.nio.ByteOrder

@RunWith(AndroidJUnit4::class)
class KeelMounterTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()

    @Test
    fun nativeBatchMountsAndDefersComposingText() {
        lateinit var view: KeelView
        instrumentation.runOnMainSync { view = KeelView(instrumentation.targetContext) }
        view.mountBatch(batch(0 to 1, 0 to 2, 6 to 2, 0 to 3, 6 to 3, text = "初😀\u0000 value"))
        instrumentation.waitForIdleSync()
        lateinit var input: EditText
        instrumentation.runOnMainSync {
            assertEquals("初😀\u0000 value", view.hatch(2, KeelLabel::class.java)?.contentDescription)
            input = checkNotNull(view.hatch(3, EditText::class.java))
            assertEquals("tnum", input.fontFeatureSettings)
            assertEquals("初😀\u0000 value", input.text.toString())
            input.text.setSpan(Any(), 0, 1, Editable.SPAN_EXCLUSIVE_EXCLUSIVE)
            BaseInputConnection.setComposingSpans(input.text)
            view.flushDeferredText()
            assertTrue(view.hasMarkedText())
            assertTrue(view.isHumanEditing())
        }

        view.mountBatch(batch(6 to 3, text = "first"))
        view.mountBatch(batch(6 to 3, text = "latest"))
        instrumentation.waitForIdleSync()
        instrumentation.runOnMainSync {
            assertEquals("初😀\u0000 value", input.text.toString())
            BaseInputConnection.removeComposingSpans(input.text)
            view.flushDeferredText()
            assertFalse(view.hasMarkedText())
            assertEquals("latest", input.text.toString())
        }

        // Full-frame rejection precedes mutation, even after a valid removal.
        assertThrows(IllegalArgumentException::class.java) {
            view.mountBatch(batch(1 to 2, 6 to 99, text = "unknown node"))
        }
        instrumentation.runOnMainSync { assertNotNull(view.hatch(2, KeelLabel::class.java)) }
        view.mountBatch(batch(1 to 1))
        instrumentation.waitForIdleSync()
        instrumentation.runOnMainSync {
            assertNull(view.hatch(2, KeelLabel::class.java))
            assertNull(view.hatch(3, EditText::class.java))
        }
    }

    @Test
    fun nativeTextPreparationCachesAStaticLayoutPerWidthAndFeature() {
        val prepared = KeelTextMeasure.prepare("123456 123456", Int.MIN_VALUE, 20f, 75f)
        assertSame(prepared, KeelTextMeasure.prepare("123456 123456", Int.MIN_VALUE, 20f, 75f))
        assertEquals("tnum", prepared.layout.paint.fontFeatureSettings)
        assertTrue(prepared.layout.lineCount > 1)
        val wide = KeelTextMeasure.prepare("123456 123456", 0, 20f, 300f)
        assertEquals(1, wide.layout.lineCount)
        assertNull(wide.layout.paint.fontFeatureSettings)
    }

    private fun batch(vararg commands: Pair<Int, Int>, text: String = ""): ByteBuffer {
        val utf8 = text.toByteArray()
        val size = 16 + 44 * commands.size + utf8.size
        val buffer = ByteBuffer.allocateDirect(size).order(ByteOrder.LITTLE_ENDIAN)
        buffer.putInt(0x31424d4b).putShort(1).putShort(0).putInt(size).putInt(commands.size)
        for ((opcode, id) in commands) {
            val start = buffer.position()
            buffer.putInt(opcode).putInt(id)
            when (opcode) {
                0 -> buffer.putInt(if (id == 1) 0 else 1).putInt(0).putInt(id)
                    .put(when (id) { 2 -> 1; 3 -> 5; else -> 0 }.toByte())
                6 -> buffer.putInt(utf8.size).putInt(utf8.size).putInt(Int.MIN_VALUE).putFloat(16f)
            }
            buffer.position(start + 44)
        }
        buffer.put(utf8).flip()
        return buffer
    }
}
