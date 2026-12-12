// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

package org.citra.citra_emu.acnl

import android.app.Dialog
import android.content.Context
import android.content.DialogInterface
import android.graphics.Color
import android.net.Uri
import android.os.Bundle
import android.provider.OpenableColumns
import android.view.Gravity
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.fragment.app.DialogFragment
import androidx.lifecycle.lifecycleScope
import com.google.android.material.button.MaterialButton
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.materialswitch.MaterialSwitch
import java.io.File
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.citra.citra_emu.NativeLibrary

/**
 * The launcher's Mods window (the PC launcher's ModManagerDialog): which mods are on, their load order, what each one
 * needs, adding one from a .zip or a folder, removing one. Changes apply the next time the game starts.
 */
class AcnlModsDialog : DialogFragment() {
    private var manager: AcnlMods? = null
    private lateinit var list: LinearLayout
    private lateinit var hint: TextView

    private val pickZip = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
        if (uri != null) {
            addZip(uri, false)
        }
    }
    private val pickFolder = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri: Uri? ->
        if (uri != null) {
            addFolder(File(NativeLibrary.getNativePath(uri)), false)
        }
    }

    override fun onCreateDialog(savedInstanceState: Bundle?): Dialog {
        val c = requireContext()
        val content = LinearLayout(c).apply {
            orientation = LinearLayout.VERTICAL
            val p = AcnlUi.dp(c, 18)
            setPadding(p, p, p, p)
        }
        content.addView(AcnlUi.text(c, "Mods", 22f, true))
        hint = AcnlUi.text(
            c,
            "Switch on the mods to play with. They load from top to bottom: where two mods change the same file, the " +
                "lower one wins. Tap a mod for its details. Changes apply the next time you press Play.",
            13f, color = AcnlUi.SUBTLE
        )
        content.addView(hint)
        val card = AcnlUi.card(c)
        list = LinearLayout(c).apply { orientation = LinearLayout.VERTICAL }
        card.addView(list)
        content.addView(card)
        val addZip = AcnlUi.button(c, "Add from a .zip", AcnlUi.YELLOW, AcnlUi.TEXT) { pickZip.launch(arrayOf("application/zip", "*/*")) }
        val addFolder = AcnlUi.button(c, "Add from a folder", AcnlUi.YELLOW, AcnlUi.TEXT) { pickFolder.launch(null) }
        content.addView(AcnlUi.sideBySide(c, addZip, addFolder).apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
                .apply { topMargin = AcnlUi.dp(c, 14) }
        })

        val scroll = ScrollView(c).apply { addView(content) }
        val dialog = MaterialAlertDialogBuilder(c)
            .setView(scroll)
            .setPositiveButton("Done", null)
            .create()
        dialog.window?.setBackgroundDrawable(AcnlUi.rounded(c, AcnlUi.BG, radius = 26))
        load(null)
        return dialog
    }

    override fun onDismiss(dialog: DialogInterface) {
        super.onDismiss(dialog)
        (parentFragment as? AcnlLauncherFragment)?.modsChanged()
    }

    /** Reads the mods folder (off the main thread), then shows it; select: a mod's folder to show the details of */
    private fun load(select: String?, change: ((AcnlMods) -> Unit)? = null, after: (() -> Unit)? = null) {
        lifecycleScope.launch(Dispatchers.IO) {
            val m = try {
                manager ?: AcnlMods(AcnlBoot.userDir()).also { it.adoptOldFolder() }
            } catch (e: Exception) {
                null
            }
            try {
                if (m != null) {
                    change?.invoke(m) ?: m.reload()
                }
            } catch (e: Exception) {
                toast("That did not work: ${e.message}")
            }
            withContext(Dispatchers.Main) {
                manager = m
                if (isAdded) {
                    fill()
                    if (select != null && m != null) {
                        val i = m.mods.indexOfFirst { it.folder == select }
                        if (i >= 0) {
                            details(i)
                        }
                    }
                    after?.invoke()
                }
            }
        }
    }

    private fun fill() {
        val c = requireContext()
        list.removeAllViews()
        val m = manager
        if (m == null || m.mods.isEmpty()) {
            list.addView(
                AcnlUi.text(
                    c,
                    "No mods yet. Add one from a .zip or a folder, or put its folder into ACNL/mods yourself.",
                    14f
                )
            )
            return
        }
        for ((i, mod) in m.mods.withIndex()) {
            list.addView(row(c, m, i, mod))
        }
    }

    private fun summary(m: AcnlMods, i: Int, mod: AcnlMods.Mod): Pair<String, Boolean> {
        val what = mutableListOf<String>()
        if (mod.files > 0) {
            what.add("${mod.files} file${if (mod.files == 1) "" else "s"}")
        }
        if (mod.hasCode) {
            what.add("code")
        }
        val missing = m.missing(i)
        if (mod.needs.isNotEmpty()) {
            what.add(
                if (missing.isEmpty() || !mod.enabled) "needs ${mod.needs.joinToString(", ")}"
                else "⚠ needs ${missing.joinToString(", ")}"
            )
        }
        return (if (what.isEmpty()) "empty" else what.joinToString("  ·  ")) to (mod.enabled && missing.isNotEmpty())
    }

    private fun row(c: Context, m: AcnlMods, i: Int, mod: AcnlMods.Mod): LinearLayout {
        val (text, warn) = summary(m, i, mod)
        val texts = LinearLayout(c).apply {
            orientation = LinearLayout.VERTICAL
            val p = AcnlUi.dp(c, 8)
            setPadding(p, p, p, p)
            background = AcnlUi.pressable(c)
            isClickable = true
            isFocusable = true
            addView(AcnlUi.text(c, mod.name + if (mod.version.isNotEmpty()) "   ${mod.version}" else "", 16f, true))
            addView(AcnlUi.text(c, text, 13f, color = if (warn) Color.parseColor("#D04030") else AcnlUi.SUBTLE))
            setOnClickListener { details(i) }
        }
        val switch = MaterialSwitch(c).apply {
            isChecked = mod.enabled
            setOnCheckedChangeListener { _, on -> switched(i, on) }
        }
        return LinearLayout(c).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(texts, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            addView(switch)
        }
    }

    /** On or off; what it needs is offered to be switched on with it, and the mods that need it are told about */
    private fun switched(i: Int, on: Boolean) {
        val m = manager ?: return
        val mod = m.mods.getOrNull(i) ?: return
        if (on) {
            val off = mod.needs.mapNotNull { need -> m.indexOf(need).takeIf { it >= 0 && !m.mods[it].enabled } }
            if (off.isEmpty()) {
                load(null, change = { it.setEnabled(i, true) })
                return
            }
            val names = off.joinToString(", ") { m.mods[it].name }
            MaterialAlertDialogBuilder(requireContext())
                .setMessage("\"${mod.name}\" needs $names, which is off. Turn ${if (off.size == 1) "it" else "them"} on too?")
                .setPositiveButton("Yes") { _, _ -> load(null, change = { mm -> mm.setEnabled(i, true); off.forEach { mm.setEnabled(it, true) } }) }
                .setNegativeButton("No") { _, _ -> load(null, change = { mm -> mm.setEnabled(i, true) }) }
                .setOnCancelListener { load(null, change = { mm -> mm.setEnabled(i, true) }) }
                .show()
        } else {
            val neededBy = m.neededBy(i)
            if (neededBy.isEmpty()) {
                load(null, change = { it.setEnabled(i, false) })
                return
            }
            MaterialAlertDialogBuilder(requireContext())
                .setMessage(
                    "${neededBy.joinToString(", ")} need${if (neededBy.size == 1) "s" else ""} \"${mod.name}\" and will " +
                        "do nothing without it. Turn it off anyway?"
                )
                .setPositiveButton("Turn it off") { _, _ -> load(null, change = { mm -> mm.setEnabled(i, false) }) }
                .setNegativeButton(android.R.string.cancel) { _, _ -> fill() }
                .setOnCancelListener { fill() }
                .show()
        }
    }

    /** A mod's details, with moving it in the load order and removing it */
    private fun details(i: Int) {
        val m = manager ?: return
        val mod = m.mods.getOrNull(i) ?: return
        val lines = mutableListOf<String>()
        if (mod.author.isNotEmpty()) {
            lines.add("By ${mod.author}")
        }
        if (mod.description.isNotEmpty()) {
            lines.add(mod.description)
        }
        for (need in mod.needs) {
            val k = m.indexOf(need)
            val status = when {
                k < 0 -> "not installed: this mod does nothing without it"
                !m.mods[k].enabled -> "off: turn it on, or this mod does nothing"
                else -> "installed and on"
            }
            lines.add("Needs $need ($status)")
        }
        m.neededBy(i).takeIf { it.isNotEmpty() }?.let { lines.add("Needed by: ${it.joinToString(", ")}") }
        if (mod.hasCode) {
            lines.add(
                "Changes the game's code. This game was recompiled with one set of code changes; what another mod " +
                    "changes runs through the slower emulator instead."
            )
        }
        m.shared(i).takeIf { it.isNotEmpty() }?.let { lines.add("Changes files that these do too: ${it.joinToString("; ")}") }
        lines.add("Position ${i + 1} of ${m.mods.size} in the load order")
        lines.add("Folder: ACNL/mods/${mod.folder}")

        val c = requireContext()
        val box = LinearLayout(c).apply {
            orientation = LinearLayout.VERTICAL
            val p = AcnlUi.dp(c, 22)
            setPadding(p, AcnlUi.dp(c, 8), p, 0)
            addView(AcnlUi.text(c, lines.joinToString("\n\n"), 14f))
        }
        val up = button(c, "Move up", i > 0)
        val down = button(c, "Move down", i < m.mods.size - 1)
        box.addView(AcnlUi.sideBySide(c, up, down).apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
                .apply { topMargin = AcnlUi.dp(c, 14) }
        })
        val dialog = MaterialAlertDialogBuilder(c)
            .setTitle(mod.name + if (mod.version.isNotEmpty()) "  ${mod.version}" else "")
            .setView(box)
            .setPositiveButton("Close", null)
            .setNeutralButton("Remove") { _, _ -> confirmRemove(i) }
            .create()
        up.setOnClickListener { dialog.dismiss(); load(mod.folder, change = { it.move(i, -1) }) }
        down.setOnClickListener { dialog.dismiss(); load(mod.folder, change = { it.move(i, 1) }) }
        dialog.show()
    }

    private fun button(c: Context, s: String, enabled: Boolean): MaterialButton =
        AcnlUi.button(c, s, AcnlUi.YELLOW, AcnlUi.TEXT) {}.apply { isEnabled = enabled; alpha = if (enabled) 1f else 0.4f }

    private fun confirmRemove(i: Int) {
        val mod = manager?.mods?.getOrNull(i) ?: return
        MaterialAlertDialogBuilder(requireContext())
            .setTitle("Remove ${mod.name}?")
            .setMessage("Its folder is deleted from the phone (ACNL/mods/${mod.folder}).")
            .setPositiveButton("Remove") { _, _ ->
                load(null, change = { if (!it.remove(i)) toast("Could not remove \"${mod.name}\" completely.") })
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun addZip(uri: Uri, replace: Boolean) {
        val c = requireContext()
        val name = displayName(c, uri) ?: "Mod.zip"
        add(replace, { addZip(uri, true) }) { m -> m.addZip(name, { c.contentResolver.openInputStream(uri) }, replace) }
    }

    private fun addFolder(folder: File, replace: Boolean) {
        add(replace, { addFolder(folder, true) }) { m -> m.addFolder(folder, replace) }
    }

    private fun add(replace: Boolean, again: (Boolean) -> Unit, action: (AcnlMods) -> AcnlMods.Added) {
        var result: AcnlMods.Added? = null
        toast("Adding the mod…")
        load(null, change = { m -> result = action(m) }) {
            when (val r = result) {
                is AcnlMods.Added.Done -> toast("Added \"${r.folder}\".")
                is AcnlMods.Added.Exists -> if (!replace && isAdded) {
                    MaterialAlertDialogBuilder(requireContext())
                        .setMessage("\"${r.folder}\" is already installed. Replace it?")
                        .setPositiveButton("Replace") { _, _ -> again(true) }
                        .setNegativeButton(android.R.string.cancel, null)
                        .show()
                }
                is AcnlMods.Added.Failed -> toast(r.why)
                null -> toast("Could not add the mod.")
            }
        }
    }

    private fun displayName(c: Context, uri: Uri): String? = try {
        c.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use {
            if (it.moveToFirst()) it.getString(0) else null
        }
    } catch (e: Exception) {
        null
    }

    private fun toast(message: String) {
        val a = activity ?: return
        a.runOnUiThread { Toast.makeText(a.applicationContext, message, Toast.LENGTH_LONG).show() }
    }
}
