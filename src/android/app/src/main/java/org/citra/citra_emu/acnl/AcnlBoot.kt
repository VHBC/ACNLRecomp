// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

package org.citra.citra_emu.acnl

import android.os.Handler
import android.os.Looper
import android.widget.Toast
import java.io.File
import org.citra.citra_emu.CitraApplication
import org.citra.citra_emu.NativeLibrary
import org.citra.citra_emu.utils.Log

/** What the PC launcher's Play does, before every start of the game (EmulationFragment, on the emulation thread). */
object AcnlBoot {
    fun userDir(): File = File(NativeLibrary.getUserDirectory())

    /**
     * False: the town could not be prepared, and the game must not start (it would play whatever save the last start
     * pointed it at, or a new one, without the backup: 2026-11-26).
     */
    fun prepare(): Boolean {
        // an earlier game still closing (Close, then Play at once) finishes first: its shutdown and this town's
        // backup must not overlap (2026-12-03, A12-11)
        NativeLibrary.acnlWaitStopped()
        try {
            val user = userDir()
            val library = SaveLibrary(user)
            val (save, meta, ext) = library.prepareForPlay()
            NativeLibrary.acnlSetSaveRedirect(
                library.nativePath(save, true),
                library.nativePath(meta, false),
                library.nativePath(ext, true)
            )
            Log.info("[ACNL] playing town ${library.find(library.activeId)?.name} (${library.nativePath(save, true)})")
        } catch (e: Exception) {
            Log.error("[ACNL] could not prepare the town: $e")
            return false
        }
        try {
            // the mod manager's mods, in load order (none set: the game reads load/mods/<title>/ as before)
            val mods = AcnlMods(userDir()).also { it.adoptOldFolder() }
            if (mods.available) {
                val dirs = mods.activeNativeDirs()
                NativeLibrary.acnlSetMods(dirs)
                Log.info("[ACNL] mods on: ${mods.mods.filter { it.enabled }.joinToString(", ") { it.folder }.ifEmpty { "none" }}")
            }
        } catch (e: Exception) {
            Log.error("[ACNL] could not read the mods: $e")
        }
        val hz = AcnlOptions.bootRate
        // about 60 is the 3DS's own 59.83 Hz: the game exactly as it is
        NativeLibrary.acnlSetRefreshRate(if (hz in 58..62) 0.0 else hz.toDouble())
        NativeLibrary.acnlSetInterpolate(AcnlOptions.smooth)
        NativeLibrary.acnlSetAntiAliasing(AcnlOptions.fxaa)
        NativeLibrary.acnlSetTextSpeed(AcnlOptions.textSpeed)
        // the mod is native code in this build: its debug switch is set directly (no debug.bin any more)
        NativeLibrary.acnlSetModDebug(AcnlOptions.debugMode)
        for (k in AcnlOptions.soundNames.indices) {
            NativeLibrary.acnlSetSoundVolume(k, AcnlOptions.sound(k))
        }
        try {
            AcnlChat.apply()
        } catch (e: Throwable) { // the chat must never keep the game from starting
            Log.error("[ACNL] chat: setup failed: $e")
        }
        return true
    }

    /** The town could not be prepared: says so, and closes the game screen without starting the game */
    fun refuse() {
        Handler(Looper.getMainLooper()).post {
            Toast.makeText(
                CitraApplication.appContext,
                "Could not get the town ready (is the phone's storage full?). The game was not started.",
                Toast.LENGTH_LONG
            ).show()
        }
        NativeLibrary.exitEmulationActivity(NativeLibrary.CoreError.ShutdownRequested.value)
    }

    /** The mod's debug switch is usable: always, now that the mod is native code in the game itself */
    fun debugUsable(): Boolean = true
}
