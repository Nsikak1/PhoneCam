package ng.name.nsikak.phonecam

/**
 * Phone screen power state while streaming, set by the desktop (`phonecamd ctl power ...`).
 *  - NORMAL: preview and overlay as usual.
 *  - DIM: all-black screen at the lowest backlight (OLED pixels off). Tap the screen to wake.
 *  - OFF: all-black at brightness 0.0, which switches the backlight off on most LCDs. The screen is still
 *    logically on, so the camera, encoder and network keep running (a real screen-off would stop the camera,
 *    because the camera is owned by the visible activity).
 */
object PowerMode {
    const val NORMAL = 0
    const val DIM = 1
    const val OFF = 2

    @Volatile var mode = NORMAL
        private set
    @Volatile var listener: (() -> Unit)? = null

    fun set(m: Int) {
        val n = m.coerceIn(NORMAL, OFF)
        if (n == mode) return
        mode = n
        listener?.invoke()
    }
}
