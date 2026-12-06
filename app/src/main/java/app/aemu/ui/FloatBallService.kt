/* Added for AEmulator Plus, 2026-12-06: the minimize menu entry leaves the machine running and puts a ball over the
 * launcher instead of taking the window away. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.ui

import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.PixelFormat
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.IBinder
import android.provider.Settings
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.view.WindowManager
import android.widget.TextView
import kotlin.math.abs
import kotlin.math.max

/**
 * The floating ball a minimized machine becomes.
 *
 * The window is not closed: [VmActivity.minimizeToBall] sends this service up and calls `moveTaskToBack`, so the machine
 * keeps running in its own process (its Keeper holds the foreground service) while the ball floats over the launcher and
 * other apps. A tap brings the window back through [TabNav.openVm], which reorders the existing instance to the front
 * instead of starting a second one; a drag moves the ball and docks it to the nearer edge.
 *
 * The ball needs `SYSTEM_ALERT_WINDOW`, granted once from the system settings (the menu entry asks for it). It shows the
 * first letter of the machine's name — a live thumbnail would mean capturing frames the whole time the window is away.
 */
class FloatBallService : Service() {
    companion object {
        private const val EXTRA_ID = "id"
        private const val EXTRA_TITLE = "title"
        private const val ACTION_DISMISS = "app.aemu.action.DISMISS_BALL"
        private const val PREFS = "float_ball"
        private const val KEY_X = "x"
        private const val KEY_Y = "y"

        /** true when the ball may be drawn: it is an overlay window, so the system has to allow it first */
        fun allowed(ctx: Context): Boolean = Build.VERSION.SDK_INT < 23 || Settings.canDrawOverlays(ctx)

        /** Puts the ball up for machine [id]; the previous ball (another machine's) is replaced. */
        fun show(ctx: Context, id: String, title: String) {
            if (!allowed(ctx)) return
            runCatching {
                ctx.startService(Intent(ctx, FloatBallService::class.java)
                    .putExtra(EXTRA_ID, id).putExtra(EXTRA_TITLE, title))
            }
        }

        /**
         * Takes the ball away, but only the one of machine [id]: another machine's window coming to the front must not
         * drop it. Sent as a command, so a service that is not running is not brought up for nothing.
         */
        fun dismiss(ctx: Context, id: String) {
            runCatching {
                ctx.startService(Intent(ctx, FloatBallService::class.java)
                    .setAction(ACTION_DISMISS).putExtra(EXTRA_ID, id))
            }
        }
    }

    private var wm: WindowManager? = null
    private var ball: TextView? = null
    private var params: WindowManager.LayoutParams? = null
    private var machine: String? = null
    private var title: String = "Android"

    override fun onBind(i: Intent?): IBinder? = null

    override fun onStartCommand(i: Intent?, flags: Int, id: Int): Int {
        if (i != null && i.action == ACTION_DISMISS) {
            // no ball here (the command brought this service up for nothing), or it is this machine's
            if (machine == null || i.getStringExtra(EXTRA_ID) == machine) stopSelf()
            return START_NOT_STICKY
        }
        i?.getStringExtra(EXTRA_ID)?.let { machine = it }
        i?.getStringExtra(EXTRA_TITLE)?.let { title = it.ifBlank { "Android" } }
        runCatching { showBall() }.onFailure { stopSelf() }
        return START_STICKY
    }

    private fun showBall() {
        ball?.let { v ->                                // a second machine's minimize only renames the ball
            v.text = initial()
            v.contentDescription = title
            return
        }
        val dm = resources.displayMetrics
        val density = dm.density
        val size = (56 * density).toInt()
        val margin = (8 * density).toInt()

        val lp = WindowManager.LayoutParams(
            size, size,
            WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN,
            PixelFormat.TRANSLUCENT,
        ).apply {
            gravity = Gravity.TOP or Gravity.START
            val p = getSharedPreferences(PREFS, MODE_PRIVATE)
            x = p.getInt(KEY_X, dm.widthPixels - size - margin).coerceIn(0, max(0, dm.widthPixels - size))
            y = p.getInt(KEY_Y, dm.heightPixels / 2 - size / 2).coerceIn(0, max(0, dm.heightPixels - size))
        }

        val view = TextView(this).apply {
            text = initial()
            setTextColor(Color.WHITE)
            textSize = 22f
            gravity = Gravity.CENTER
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(0xEF202124.toInt())
                setStroke((1.5f * density).toInt().coerceAtLeast(1), 0x40FFFFFF)
            }
            elevation = 10 * density
            contentDescription = title
        }
        view.setOnTouchListener(Drag(lp))

        wm = getSystemService(WINDOW_SERVICE) as WindowManager
        wm?.addView(view, lp)
        ball = view
        params = lp
    }

    private fun initial(): String = title.trim().take(1).uppercase().ifEmpty { "A" }

    /** Drag to move, release to dock at the nearer edge, a tap (no movement past the slop) opens the window. */
    private inner class Drag(private val lp: WindowManager.LayoutParams) : View.OnTouchListener {
        private val slop = ViewConfiguration.get(this@FloatBallService).scaledTouchSlop
        private var downX = 0f
        private var downY = 0f
        private var fromX = 0
        private var fromY = 0
        private var moved = false

        override fun onTouch(v: View, e: MotionEvent): Boolean {
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    downX = e.rawX; downY = e.rawY; fromX = lp.x; fromY = lp.y; moved = false
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = e.rawX - downX
                    val dy = e.rawY - downY
                    if (!moved && (abs(dx) > slop || abs(dy) > slop)) moved = true
                    if (moved) {
                        val dm = resources.displayMetrics
                        lp.x = (fromX + dx).toInt().coerceIn(0, max(0, dm.widthPixels - lp.width))
                        lp.y = (fromY + dy).toInt().coerceIn(0, max(0, dm.heightPixels - lp.height))
                        runCatching { wm?.updateViewLayout(v, lp) }
                    }
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    if (moved) dock(lp) else if (e.actionMasked == MotionEvent.ACTION_UP) open()
                }
            }
            return true
        }
    }

    private fun dock(lp: WindowManager.LayoutParams) {
        val dm = resources.displayMetrics
        val margin = (8 * dm.density).toInt()
        lp.x = if (lp.x + lp.width / 2 < dm.widthPixels / 2) margin else dm.widthPixels - lp.width - margin
        runCatching { wm?.updateViewLayout(ball, lp) }
        getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_X, lp.x).putInt(KEY_Y, lp.y).apply()
    }

    private fun open() {
        val id = machine
        stopSelf()
        if (id != null) runCatching { TabNav.openVm(this, id) }
    }

    /** The screen turned: the ball was placed in the old orientation, keep it inside the new one. */
    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        val lp = params ?: return
        val v = ball ?: return
        val dm = resources.displayMetrics
        lp.x = lp.x.coerceIn(0, max(0, dm.widthPixels - lp.width))
        lp.y = lp.y.coerceIn(0, max(0, dm.heightPixels - lp.height))
        runCatching { wm?.updateViewLayout(v, lp) }
    }

    override fun onDestroy() {
        ball?.let { v -> runCatching { wm?.removeView(v) } }
        ball = null
        params = null
        wm = null
        super.onDestroy()
    }
}
