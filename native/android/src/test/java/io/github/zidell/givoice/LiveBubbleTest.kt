package io.github.zidell.givoice

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class LiveBubbleTest {
    @Test fun hiddenUntilTextThenCenteredGrowthWithTextOnly() {
        val bubble = BubbleMotion()
        bubble.advance(360f, 0f, true, 1f, true)
        assertEquals(0f, bubble.width, 0.01f)
        bubble.advance(360f, 100f, true, 1f, true)
        assertEquals(24f + 112f * 0.15f, bubble.width, 0.01f)
        repeat(120) { bubble.advance(360f, 100f, true, 1f, true) }
        assertEquals(136f, bubble.width, 0.01f)
        assertEquals(0f, bubble.scroll, 0f)
        bubble.advance(360f, 50f, false, 1f, true)
        assertEquals(136f, bubble.width, 0.01f)
    }

    @Test fun phoneAndTabletClipAndSlideOnlyForward() {
        for (available in listOf(300f, 800f)) {
            val bubble = BubbleMotion()
            repeat(100) { bubble.advance(available, 600f, false, 1f, true) }
            val width = minOf(403f, available)
            assertEquals(width, bubble.width, 0.01f)
            val scroll = bubble.scroll
            assertEquals(600f - (width - 24f), scroll, 0.01f)
            bubble.advance(available, 590f, false, 1f, true)
            assertEquals(scroll, bubble.scroll, 0.01f)
            bubble.advance(available, 640f, false, 1f, false)
            assertTrue(bubble.scroll > scroll)
            assertEquals(false, bubble.moving())
        }
    }
}
