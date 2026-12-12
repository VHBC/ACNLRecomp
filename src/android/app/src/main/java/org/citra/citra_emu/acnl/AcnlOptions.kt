// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

package org.citra.citra_emu.acnl

import android.app.Activity
import android.content.Context
import android.content.SharedPreferences
import android.os.Build
import android.view.Display
import org.citra.citra_emu.CitraApplication
import org.citra.citra_emu.NativeLibrary

/** The launcher's and game menu's own options (the PC build keeps the same ones in acnl_launcher.ini). */
object AcnlOptions {
    private val prefs: SharedPreferences
        get() = CitraApplication.appContext.getSharedPreferences("acnl_options", Context.MODE_PRIVATE)

    val soundNames = listOf("Music", "Voices", "Effects", "Ambience", "Menus")

    /** Frames a second: 0 matches the display */
    var frameRate: Int
        get() = prefs.getInt("frame_rate", 60)
        set(v) = prefs.edit().putInt("frame_rate", v).apply()

    /** Motion between the game's 30 steps a second: interpolated (true) or predicted */
    var smooth: Boolean
        get() = prefs.getBoolean("smooth", true)
        set(v) = prefs.edit().putBoolean("smooth", v).apply()

    var fxaa: Boolean
        get() = prefs.getBoolean("fxaa", false)
        set(v) = prefs.edit().putBoolean("fxaa", v).apply()

    /** How fast talk text types, percent of the game's own (0: a page at once) */
    var textSpeed: Int
        get() = prefs.getInt("text_speed", 100)
        set(v) = prefs.edit().putInt("text_speed", v).apply()

    var debugMode: Boolean
        get() = prefs.getBoolean("debug_mode", false)
        set(v) = prefs.edit().putBoolean("debug_mode", v).apply()

    /** The villager chat (hold R + A on a villager): Claude through the chat helper in Termux */
    var villagerChat: Boolean
        get() = prefs.getBoolean("villager_chat", true)
        set(v) = prefs.edit().putBoolean("villager_chat", v).apply()

    /** The chat helper's token, made once: the helper answers only this app */
    val chatToken: String
        get() = prefs.getString("chat_token", null)
            ?: java.util.UUID.randomUUID().toString().replace("-", "").also {
                prefs.edit().putString("chat_token", it).apply()
            }

    /** The game file chosen in the launcher: the emulator's Game entry as JSON; empty: not chosen (New Leaf found
     *  in the game list is used then) */
    var gamePath: String
        get() = prefs.getString("game", "") ?: ""
        set(v) = prefs.edit().putString("game", v).apply()

    fun sound(kind: Int): Int = prefs.getInt("sound_$kind", 100)
    fun setSound(kind: Int, percent: Int) = prefs.edit().putInt("sound_$kind", percent).apply()

    /** The frame rate this start uses (set by EmulationActivity when it picks the display mode) */
    @Volatile
    var bootRate: Int = 60

    private fun display(activity: Activity): Display? =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            activity.display
        } else {
            @Suppress("DEPRECATION")
            activity.windowManager.defaultDisplay
        }

    /** The display's refresh rates (whole Hz, 50 and up), lowest first */
    fun displayRates(activity: Activity): List<Int> {
        val modes = display(activity)?.supportedModes ?: return listOf(60)
        val rates = modes.map { Math.round(it.refreshRate) }.filter { it >= 50 }.distinct().sorted()
        return rates.ifEmpty { listOf(60) }
    }

    fun chosenRate(activity: Activity): Int =
        if (frameRate == 0) displayRates(activity).last() else frameRate

    fun rateLabel(activity: Activity, rate: Int): String =
        if (rate == 0) {
            "Match the display (${displayRates(activity).last()} fps)"
        } else {
            "$rate fps"
        }

    /** EmulationActivity: the display mode for the chosen frame rate (Android holds games at 60 Hz otherwise) */
    fun applyDisplayMode(activity: Activity) {
        // a game already running (the activity recreated by a rotation) keeps the rate it started with; the
        // in-game "next start" choice waits for the next start (2026-12-03, A12-8: it switched the display at once)
        val want = if (NativeLibrary.isRunning()) bootRate else chosenRate(activity)
        bootRate = want
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.M) {
            return
        }
        val d = display(activity) ?: return
        val current = d.mode
        val all = d.supportedModes.toList()
        val sameSize = all.filter {
            it.physicalWidth == current.physicalWidth && it.physicalHeight == current.physicalHeight
        }.ifEmpty { all }
        // the mode at that rate, else the slowest one that is a multiple of it, else the fastest
        val pick = sameSize.firstOrNull { Math.round(it.refreshRate) == want }
            ?: sameSize.filter { Math.round(it.refreshRate) % want == 0 }.minByOrNull { it.refreshRate }
            ?: sameSize.maxByOrNull { it.refreshRate }
            ?: return
        val attrs = activity.window.attributes
        attrs.preferredDisplayModeId = pick.modeId
        activity.window.attributes = attrs
    }
}
