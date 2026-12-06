/* Added for AEmulator Plus, 2026-12-06: the minimize menu entry leaves the machine running and puts a ball over the
 * launcher instead of taking the window away. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.ui

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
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
import app.aemu.R
import app.aemu.core.VmSlots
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
 * The service is a foreground one: with nothing but an overlay window it sits at the bottom of the process list and the
 * system is free to collect it after a while, which is exactly what a ball that is supposed to stay for hours must not
 * do. Its notification is quiet (IMPORTANCE_LOW, no badge) and carries the way back and a way to put the ball away; the
 * machine itself is not touched by either.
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
        private const val KEY_ID = "id"
        private const val KEY_TITLE = "title"
        private const val CHANNEL = "float_ball"
        private const val NOTIF_ID = 0x8A11

        /** true when the ball may be drawn: it is an overlay window, so the system has to allow it first */
        fun allowed(ctx: Context): Boolean = Build.VERSION.SDK_INT < 23 || Settings.canDrawOverlays(ctx)

        /**
         * Puts the ball up for machine [id]; the previous ball (another machine's) is replaced. False when the system
         * refused the service (the overlay permission is there but background starts are not allowed), so the caller
         * can keep the window instead of sending it away with nothing to come back by.
         */
        fun show(ctx: Context, id: String, title: String): Boolean {
            if (!allowed(ctx)) return false
            // remembered before the process can be restarted: a sticky restart arrives with a null intent
            prefs(ctx).edit().putString(KEY_ID, id).putString(KEY_TITLE, title).apply()
            val ok = runCatching {
                ctx.startForegroundService(Intent(ctx, FloatBallService::class.java)
                    .putExtra(EXTRA_ID, id).putExtra(EXTRA_TITLE, title))
            }.isSuccess
            if (!ok) prefs(ctx).edit().remove(KEY_ID).remove(KEY_TITLE).apply()
            return ok
        }

        /**
         * Takes the ball away, but only the one of machine [id]: another machine's window coming to the front must not
         * drop it. Nothing is started when the ball belongs to another machine or is not up at all.
         */
        fun dismiss(ctx: Context, id: String) {
            val p = prefs(ctx)
            if (p.getString(KEY_ID, null) != id) return
            p.edit().remove(KEY_ID).remove(KEY_TITLE).apply()
            runCatching { ctx.stopService(Intent(ctx, FloatBallService::class.java)) }
        }

        /** the machine the ball stands for, as last asked for (survives the service, unlike [machine]) */
        private fun remembered(ctx: Context): Pair<String?, String?> {
            val p = prefs(ctx)
            return p.getString(KEY_ID, null) to p.getString(KEY_TITLE, null)
        }

        private fun prefs(ctx: Context) = ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
    }

    private var wm: WindowManager? = null
    private var ball: TextView? = null
    private var params: WindowManager.LayoutParams? = null
    private var machine: String? = null
    private var title: String = "Android"

    override fun onBind(i: Intent?): IBinder? = null

    override fun onStartCommand(i: Intent?, flags: Int, id: Int): Int {
        if (i?.action == ACTION_DISMISS) {
            // no ball here (the command brought this service up for nothing), or it is this machine's
            if (machine == null || i.getStringExtra(EXTRA_ID) == null || i.getStringExtra(EXTRA_ID) == machine) stopSelf()
            return START_NOT_STICKY
        }
        // a sticky restart has no intent: the machine is taken back from the preferences
        val (savedId, savedTitle) = remembered(this)
        machine = i?.getStringExtra(EXTRA_ID) ?: savedId ?: machine
        title = (i?.getStringExtra(EXTRA_TITLE) ?: savedTitle ?: title).ifBlank { "Android" }
        if (machine == null) { stopSelf(); return START_NOT_STICKY }   // nothing to put up

        startForegroundNow()
        runCatching { showBall() }.onFailure { stopSelf() }
        return START_STICKY
    }

    /** A foreground service with a quiet notification: this is what keeps the ball alive for hours. */
    private fun startForegroundNow() {
        val n = notification()
        if (Build.VERSION.SDK_INT >= 34) startForeground(NOTIF_ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
        else startForeground(NOTIF_ID, n)
    }

    private fun notification(): Notification {
        getSystemService(NotificationManager::class.java).createNotificationChannel(
            NotificationChannel(CHANNEL, getString(R.string.ball_channel), NotificationManager.IMPORTANCE_LOW).apply {
                description = getString(R.string.ball_channel_sub)
                setShowBadge(false)
            })
        val open = PendingIntent.getActivity(this, 0, openIntent(),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        val close = PendingIntent.getService(this, 1,
            Intent(this, FloatBallService::class.java).setAction(ACTION_DISMISS).putExtra(EXTRA_ID, machine),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        return Notification.Builder(this, CHANNEL)
            .setContentTitle(getString(R.string.ball_running, title))
            .setContentText(getString(R.string.ball_hint))
            .setSmallIcon(R.drawable.ic_stat_vm)
            .setContentIntent(open)
            .addAction(0, getString(R.string.ball_close), close)
            .setOngoing(true)
            .setShowWhen(false)
            .setPriority(Notification.PRIORITY_LOW)
            .build()
    }

    /** the notification's way back: this machine's window when it has a slot, the library otherwise */
    private fun openIntent(): Intent {
        val id = machine ?: return Intent(this, MainActivity::class.java)
        val slot = VmSlots.slotOf(this, id) ?: return Intent(this, MainActivity::class.java)
        return VmActivity.intentFor(this, slot, id).addFlags(
            Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_REORDER_TO_FRONT or Intent.FLAG_ACTIVITY_SINGLE_TOP)
    }

    private fun showBall() {
        val v = ball
        if (v != null) {                                // a second machine's minimize only renames the ball
            v.text = initial()
            v.contentDescription = title
            startForegroundNow()                        // the notification names the machine too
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
        prefs(this).edit().remove(KEY_ID).remove(KEY_TITLE).apply()   // the window is coming back: no ball to restore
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
        runCatching { stopForeground(STOP_FOREGROUND_REMOVE) }
        super.onDestroy()
    }
}
