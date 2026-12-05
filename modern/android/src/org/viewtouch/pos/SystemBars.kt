package org.viewtouch.pos

import android.app.Activity
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat

// A self-order kiosk fills the whole screen: Android's status bar and
// buttons hidden while it runs (a swipe from the edge shows them for a
// moment), back when the kiosk closes.
object SystemBars {
    @JvmStatic
    fun hide(activity: Activity, hidden: Boolean) {
        activity.runOnUiThread {
            val window = activity.window
            val bars = WindowCompat.getInsetsController(window, window.decorView)
            if (hidden) {
                bars.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                bars.hide(WindowInsetsCompat.Type.systemBars())
            } else {
                bars.show(WindowInsetsCompat.Type.systemBars())
            }
        }
    }
}
