package com.avatardroid.app
import org.junit.Assert.assertEquals
import org.junit.Test
class SignalWordTest {
    @Test fun near() = assertEquals("good", SignalWord.of(-25.4, 0.3, true))
    @Test fun further() { assertEquals("fair", SignalWord.of(-14.0, 0.8, true)); assertEquals("good", SignalWord.of(-14.0, 0.8, false)) }
    @Test fun edge() { assertEquals("WEAK", SignalWord.of(-9.0, 0.5, true)); assertEquals("fair", SignalWord.of(-9.0, 0.5, false)); assertEquals("WEAK", SignalWord.of(-21.1, 20.6, true)) }
}
