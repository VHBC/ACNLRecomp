// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

package org.citra.citra_emu.acnl

import android.app.Activity
import android.app.Dialog
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.os.Build
import android.text.Editable
import android.text.InputFilter
import android.text.InputType
import android.text.TextWatcher
import android.util.TypedValue
import android.view.Gravity
import android.view.ViewGroup
import android.view.Window
import android.view.WindowManager
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import androidx.lifecycle.LifecycleOwner
import kotlin.math.min
import org.citra.citra_emu.CitraApplication
import org.citra.citra_emu.NativeLibrary
import org.citra.citra_emu.utils.Log

/**
 * The villager chat on Android (hold R and press A on a villager): what the PC build's text box
 * (citra_qt/acnl/chat_input.cpp) and claude.exe do there. The core (native/villager_chat.cpp) talks to the chat helper
 * in Termux (android-extra/termux/chat_helper.py), which runs Claude Code on the user's own Claude subscription. Here:
 * the chat on or off, starting the helper when it doesn't answer (Termux's RUN_COMMAND: needs allow-external-apps in
 * Termux and this app's "Run commands in Termux environment" permission), and the text box for the player's line.
 */
object AcnlChat {
    private const val TERMUX = "com.termux"
    private const val RUN_COMMAND = "com.termux.permission.RUN_COMMAND"
    private const val HOME = "/data/data/com.termux/files/home"
    private const val PYTHON = "/data/data/com.termux/files/usr/bin/python3"
    private const val HELPER = "$HOME/.acnl/chat_helper.py"
    private const val MAX_CHARS = 200

    // Claude's colours, as the PC text box and the chat's message window in the game
    private val PANEL = Color.parseColor("#FAF9F5")
    private val EDGE = Color.parseColor("#ECC9B6")
    private val ORANGE = Color.parseColor("#D97757")
    private val INK = Color.parseColor("#3D3929")
    private val HINT = Color.parseColor("#8C8273")
    private val FIELD_EDGE = Color.parseColor("#E3DACC")
    private val QUIET = Color.parseColor("#F0EEE6")

    @Volatile
    private var askedPermission = false

    fun termuxInstalled(c: Context): Boolean =
        try {
            c.packageManager.getPackageInfo(TERMUX, 0)
            true
        } catch (e: PackageManager.NameNotFoundException) {
            false
        }

    /** Before every start, and when the setting changes: the core's chat on or off (off: R + A is a normal talk) */
    fun apply() {
        val c = CitraApplication.appContext
        NativeLibrary.acnlChatSetup(AcnlOptions.villagerChat && termuxInstalled(c), AcnlOptions.chatToken)
    }

    /** The core's chat helper doesn't answer: start it in Termux (on the chat's thread, again every few seconds) */
    fun startHelper() {
        val c = CitraApplication.appContext
        if (ContextCompat.checkSelfPermission(c, RUN_COMMAND) != PackageManager.PERMISSION_GRANTED) {
            val a = NativeLibrary.sEmulationActivity.get()
            if (a != null && !askedPermission) { // once a run: Android asks "Allow ACNL to run commands in Termux?"
                askedPermission = true
                a.runOnUiThread { ActivityCompat.requestPermissions(a, arrayOf(RUN_COMMAND), 0x4143) }
            }
            return
        }
        val intent = Intent().apply {
            setClassName(TERMUX, "com.termux.app.RunCommandService")
            action = "com.termux.RUN_COMMAND"
            putExtra("com.termux.RUN_COMMAND_PATH", PYTHON)
            putExtra("com.termux.RUN_COMMAND_ARGUMENTS", arrayOf(HELPER, AcnlOptions.chatToken))
            putExtra("com.termux.RUN_COMMAND_WORKDIR", HOME)
            putExtra("com.termux.RUN_COMMAND_BACKGROUND", true)
        }
        try {
            try {
                c.startService(intent)
            } catch (e: IllegalStateException) { // not allowed from the background: as a foreground service
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    c.startForegroundService(intent)
                } else {
                    throw e
                }
            }
            Log.info("[ACNL] chat: starting the chat helper in Termux")
        } catch (e: Exception) {
            Log.error("[ACNL] chat: could not start the chat helper in Termux: $e")
        }
    }

    /** The core wants the player's line (on the emulation thread): the text box, over the game */
    fun ask(villager: String) {
        val a = NativeLibrary.sEmulationActivity.get()
        if (a == null || a.isFinishing) {
            NativeLibrary.acnlChatAnswered("", false)
            return
        }
        a.runOnUiThread { show(a, villager) }
    }

    private fun show(a: Activity, villager: String) {
        // (2026-12-03, A12-3: the activity can be gone between ask() and here; showing then would crash the app)
        if (a.isFinishing || a.isDestroyed) {
            NativeLibrary.acnlChatAnswered("", false)
            return
        }
        val c: Context = a
        val dialog = Dialog(a)
        var done = false
        lateinit var edit: EditText
        // A rotation (or a dark-mode or font change) recreates the activity: Android drops the box's window without
        // its dismiss listener, and the villager waited for an answer forever (A12-3). The box answers "never mind"
        // when its activity goes.
        val owner = a as? LifecycleOwner
        lateinit var watch: LifecycleEventObserver
        fun finish(send: Boolean) {
            if (done) {
                return
            }
            done = true
            owner?.lifecycle?.removeObserver(watch)
            val line = edit.text.toString().replace(Regex("\\s+"), " ").trim() // one line, as on PC
            NativeLibrary.acnlChatAnswered(line, send && line.isNotEmpty())
            dialog.dismiss()
        }

        val banner = TextView(c).apply {
            text = "Say something to $villager"
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f)
            setTypeface(typeface, Typeface.BOLD)
            background = AcnlUi.rounded(c, ORANGE, radius = 16)
            val p = AcnlUi.dp(c, 12)
            setPadding(p, AcnlUi.dp(c, 8), p, AcnlUi.dp(c, 8))
        }
        val count = TextView(c).apply {
            setTextColor(HINT)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            text = "0 / $MAX_CHARS"
        }
        edit = EditText(c).apply {
            hint = "Say something..."
            setTextColor(INK)
            setHintTextColor(HINT)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f)
            background = AcnlUi.rounded(c, Color.WHITE, FIELD_EDGE, radius = 14)
            val p = AcnlUi.dp(c, 10)
            setPadding(p, p, p, p)
            // one line to send (the keyboard's Enter is Send), shown wrapped over a few rows
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES or
                InputType.TYPE_TEXT_FLAG_AUTO_CORRECT
            imeOptions = EditorInfo.IME_ACTION_SEND or EditorInfo.IME_FLAG_NO_EXTRACT_UI
            setHorizontallyScrolling(false)
            maxLines = 4
            filters = arrayOf(InputFilter.LengthFilter(MAX_CHARS))
            setOnEditorActionListener { _, action, _ ->
                if (action == EditorInfo.IME_ACTION_SEND || action == EditorInfo.IME_NULL) {
                    finish(true)
                    true
                } else {
                    false
                }
            }
            addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, start: Int, n: Int, after: Int) {}
                override fun onTextChanged(s: CharSequence?, start: Int, before: Int, n: Int) {}
                override fun afterTextChanged(s: Editable?) {
                    count.text = "${s?.length ?: 0} / $MAX_CHARS"
                }
            })
        }
        val cancel = AcnlUi.button(c, "Never mind", QUIET, INK) { finish(false) }
        val send = AcnlUi.button(c, "Send", ORANGE, Color.WHITE) { finish(true) }
        val row = LinearLayout(c).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(count, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            addView(cancel)
            addView(
                send,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply { marginStart = AcnlUi.dp(c, 8) }
            )
        }
        val panel = LinearLayout(c).apply {
            orientation = LinearLayout.VERTICAL
            background = AcnlUi.rounded(c, PANEL, EDGE, radius = 24)
            val p = AcnlUi.dp(c, 14)
            setPadding(p, p, p, p)
            addView(banner)
            addView(
                edit,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply { topMargin = AcnlUi.dp(c, 10) }
            )
            addView(
                row,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply { topMargin = AcnlUi.dp(c, 6) }
            )
        }

        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE)
        dialog.setContentView(panel)
        dialog.setCanceledOnTouchOutside(false)
        dialog.setOnDismissListener { finish(false) } // the back button, or the game closing under it
        watch = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_DESTROY) {
                finish(false)
            }
        }
        dialog.window?.apply {
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
            val width = min(a.resources.displayMetrics.widthPixels - AcnlUi.dp(c, 24), AcnlUi.dp(c, 560))
            setLayout(width, ViewGroup.LayoutParams.WRAP_CONTENT)
            setGravity(Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL) // just above the keyboard: the villager in view
            setDimAmount(0.15f)
            setSoftInputMode(
                WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE or
                    WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE
            )
        }
        dialog.show()
        owner?.lifecycle?.addObserver(watch)
        edit.requestFocus()
        edit.postDelayed({
            (c.getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager)
                .showSoftInput(edit, InputMethodManager.SHOW_IMPLICIT)
        }, 150)
    }
}
