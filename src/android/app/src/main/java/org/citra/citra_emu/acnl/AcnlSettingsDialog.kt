// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

package org.citra.citra_emu.acnl

import android.app.Activity
import android.app.Dialog
import android.content.Context
import android.content.res.ColorStateList
import android.os.Bundle
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.fragment.app.DialogFragment
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.materialswitch.MaterialSwitch
import com.google.android.material.slider.Slider
import kotlin.math.roundToInt
import org.citra.citra_emu.NativeLibrary
import org.citra.citra_emu.R
import org.citra.citra_emu.features.settings.model.AbstractSetting
import org.citra.citra_emu.features.settings.model.BooleanSetting
import org.citra.citra_emu.features.settings.model.IntSetting
import org.citra.citra_emu.features.settings.model.ScaledFloatSetting
import org.citra.citra_emu.features.settings.ui.SettingsActivity
import org.citra.citra_emu.features.settings.utils.SettingsFile
import org.citra.citra_emu.fragments.EmulationFragment

/**
 * The game menu's settings, all of them in one place (the PC in-game menu's Sound, Graphics and Game tabs and the
 * launcher's settings): from the launcher, and from the in-game drawer. Most apply at once; the ones marked "next start"
 * when the game starts again. The emulator's own settings (config.ini) are changed as its settings screens change them.
 */
class AcnlSettingsDialog : DialogFragment() {
    private val vulkan get() = IntSetting.GRAPHICS_API.int == 2

    override fun onCreateDialog(savedInstanceState: Bundle?): Dialog {
        val c = requireContext()
        val a = requireActivity()
        SettingsFile.readFile(SettingsFile.FILE_NAME_CONFIG) // the emulator's settings as it keeps them

        val content = LinearLayout(c).apply {
            orientation = LinearLayout.VERTICAL
            val p = AcnlUi.dp(c, 18)
            setPadding(p, p, p, p)
        }
        content.addView(AcnlUi.text(c, "Game settings", 22f, true))
        content.addView(AcnlUi.text(c, "Changes apply at once, except those marked \"next start\".", 13f, color = AcnlUi.SUBTLE))

        // ---- sound
        val sound = AcnlUi.card(c)
        sound.addView(AcnlUi.heading(c, "Sound"))
        slider(c, sound, "Master", ScaledFloatSetting.AUDIO_VOLUME.float.roundToInt().coerceIn(0, 100),
            onChange = { NativeLibrary.acnlSetMasterVolume(it / 100f) },
            onDone = {
                ScaledFloatSetting.AUDIO_VOLUME.float = it.toFloat()
                SettingsFile.saveFile(SettingsFile.FILE_NAME_CONFIG, ScaledFloatSetting.AUDIO_VOLUME)
            })
        for ((k, name) in AcnlOptions.soundNames.withIndex()) {
            slider(c, sound, name, AcnlOptions.sound(k),
                onChange = {
                    NativeLibrary.acnlSetSoundVolume(k, it)
                    AcnlOptions.setSound(k, it)
                },
                onDone = {})
        }
        content.addView(sound)

        // ---- picture
        val picture = AcnlUi.card(c)
        picture.addView(AcnlUi.heading(c, "Picture"))
        choiceRow(a, picture, "Internal resolution", R.array.resolutionFactorNames, R.array.resolutionFactorValues,
            { IntSetting.RESOLUTION_FACTOR.int }) {
            IntSetting.RESOLUTION_FACTOR.int = it
            applySetting(IntSetting.RESOLUTION_FACTOR)
        }
        choiceRow(a, picture, "Texture filter", R.array.textureFilterNames, R.array.textureFilterValues,
            { IntSetting.TEXTURE_FILTER.int }) {
            IntSetting.TEXTURE_FILTER.int = it
            applySetting(IntSetting.TEXTURE_FILTER)
        }
        val (rateRow, rateValue) = AcnlUi.optionRow(c, "Frame rate") {}
        rateValue.text = AcnlUi.rateText(a) + "  ·  next start"
        rateRow.setOnClickListener { AcnlUi.chooseRate(a) { rateValue.text = AcnlUi.rateText(a) + "  ·  next start" } }
        picture.addView(rateRow)
        val (motionRow, motionValue) = AcnlUi.optionRow(c, "Motion") {}
        motionValue.text = AcnlUi.motionText()
        motionRow.setOnClickListener { AcnlUi.chooseMotion(a) { motionValue.text = AcnlUi.motionText() } }
        picture.addView(motionRow)
        val fxaa = switch(c, picture, if (vulkan) "Smooth edges (FXAA)" else "Smooth edges (FXAA, needs Vulkan)",
            AcnlOptions.fxaa) { on ->
            AcnlOptions.fxaa = on
            NativeLibrary.acnlSetAntiAliasing(on)
        }
        fxaa.isEnabled = vulkan
        // (2026-12-03: as the PC in-game menu; both renderers take it at once. Azahar's own row is under Debug and
        // greyed while a game runs)
        switch(c, picture, "VSync (no tearing)", BooleanSetting.VSYNC.boolean) { on ->
            BooleanSetting.VSYNC.boolean = on
            applySetting(BooleanSetting.VSYNC)
        }
        switch(c, picture, "Show FPS", BooleanSetting.PERF_OVERLAY_ENABLE.boolean) { on ->
            BooleanSetting.PERF_OVERLAY_ENABLE.boolean = on
            SettingsFile.saveFile(SettingsFile.FILE_NAME_CONFIG, BooleanSetting.PERF_OVERLAY_ENABLE)
            (parentFragment as? EmulationFragment)?.updateShowPerformanceOverlay()
        }
        content.addView(picture)

        // ---- speed
        val speed = AcnlUi.card(c)
        speed.addView(AcnlUi.heading(c, "Speed"))
        val limits = intArrayOf(50, 100, 150, 200, 0)
        val limitNames = arrayOf("50%", "100% (normal)", "150%", "200%", "Unlimited")
        choiceRow(a, speed, "Speed limit", limitNames, limits, {
            if (BooleanSetting.USE_FRAME_LIMIT.boolean) IntSetting.FRAME_LIMIT.int else 0
        }) {
            BooleanSetting.USE_FRAME_LIMIT.boolean = it != 0
            SettingsFile.saveFile(SettingsFile.FILE_NAME_CONFIG, BooleanSetting.USE_FRAME_LIMIT)
            if (it != 0) {
                IntSetting.FRAME_LIMIT.int = it
            }
            applySetting(IntSetting.FRAME_LIMIT)
        }
        val turbos = intArrayOf(150, 200, 300, 400)
        choiceRow(a, speed, "Turbo speed", turbos.map { "$it%" }.toTypedArray(), turbos,
            { IntSetting.TURBO_LIMIT.int }) {
            IntSetting.TURBO_LIMIT.int = it
            applySetting(IntSetting.TURBO_LIMIT)
        }
        val texts = intArrayOf(50, 100, 200, 400, 0) // as the PC in-game menu's Game tab
        choiceRow(a, speed, "Text speed", arrayOf("Slow", "Normal", "Fast", "Very fast", "Instant"), texts,
            { AcnlOptions.textSpeed }) {
            AcnlOptions.textSpeed = it
            NativeLibrary.acnlSetTextSpeed(it)
        }
        content.addView(speed)

        // ---- villager chat (Claude through Termux)
        val chat = AcnlUi.card(c)
        chat.addView(AcnlUi.heading(c, "Villager chat"))
        val termux = AcnlChat.termuxInstalled(c)
        switch(c, chat, "Talk with Claude (hold R and press A on a villager)", AcnlOptions.villagerChat) { on ->
            AcnlOptions.villagerChat = on
            AcnlChat.apply()
        }.isEnabled = termux
        chat.addView(
            AcnlUi.text(
                c,
                if (termux) {
                    "Uses Claude Code in Termux, on your Claude subscription. Off: R + A is a normal talk."
                } else {
                    "Needs Termux, with Claude Code set up in it."
                },
                13f,
                color = AcnlUi.SUBTLE
            ).apply { setPadding(AcnlUi.dp(c, 10), AcnlUi.dp(c, 4), 0, 0) }
        )
        content.addView(chat)

        // ---- next start
        val later = AcnlUi.card(c)
        later.addView(AcnlUi.heading(c, "Next start"))
        choiceRow(a, later, "Renderer", R.array.graphicsApiNames, R.array.graphicsApiValues,
            { IntSetting.GRAPHICS_API.int }) {
            IntSetting.GRAPHICS_API.int = it
            SettingsFile.saveFile(SettingsFile.FILE_NAME_CONFIG, IntSetting.GRAPHICS_API)
            fxaa.isEnabled = vulkan
            fxaa.text = if (vulkan) "Smooth edges (FXAA)" else "Smooth edges (FXAA, needs Vulkan)"
        }
        switch(c, later, "Build shaders in the background", BooleanSetting.ASYNC_SHADERS.boolean) { on ->
            BooleanSetting.ASYNC_SHADERS.boolean = on
            SettingsFile.saveFile(SettingsFile.FILE_NAME_CONFIG, BooleanSetting.ASYNC_SHADERS)
        }
        switch(c, later, "Keep built shaders (disk cache)", BooleanSetting.DISK_SHADER_CACHE.boolean) { on ->
            BooleanSetting.DISK_SHADER_CACHE.boolean = on
            SettingsFile.saveFile(SettingsFile.FILE_NAME_CONFIG, BooleanSetting.DISK_SHADER_CACHE)
        }
        content.addView(later)

        val all = AcnlUi.button(c, "All emulator settings (controls, layout, ...)", AcnlUi.YELLOW, AcnlUi.TEXT) {
            SettingsActivity.launch(c, SettingsFile.FILE_NAME_CONFIG, "")
        }
        content.addView(all, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = AcnlUi.dp(c, 14)
        })

        val scroll = ScrollView(c).apply { addView(content) }
        val dialog = MaterialAlertDialogBuilder(c)
            .setView(scroll)
            .setPositiveButton("Done", null)
            .create()
        dialog.window?.setBackgroundDrawable(AcnlUi.rounded(c, AcnlUi.BG, radius = 26))
        return dialog
    }

    /** Saved to the emulator's config and applied to the running game, as its own settings screen does */
    private fun applySetting(setting: AbstractSetting) {
        SettingsFile.saveFile(SettingsFile.FILE_NAME_CONFIG, setting)
        NativeLibrary.reloadSettings()
    }

    private fun choiceRow(
        a: Activity,
        parent: LinearLayout,
        title: String,
        namesRes: Int,
        valuesRes: Int,
        current: () -> Int,
        onPick: (Int) -> Unit
    ) = choiceRow(a, parent, title, a.resources.getStringArray(namesRes), a.resources.getIntArray(valuesRes), current, onPick)

    /** A row showing the current choice; tapping it offers them all */
    private fun choiceRow(
        a: Activity,
        parent: LinearLayout,
        title: String,
        names: Array<String>,
        values: IntArray,
        current: () -> Int,
        onPick: (Int) -> Unit
    ): TextView {
        fun label(): String {
            val i = values.indexOf(current())
            return if (i >= 0) names[i] else "${current()}"
        }
        val (row, value) = AcnlUi.optionRow(a, title) {}
        value.text = label()
        row.setOnClickListener {
            MaterialAlertDialogBuilder(a)
                .setTitle(title)
                .setSingleChoiceItems(names, values.indexOf(current())) { d, which ->
                    onPick(values[which])
                    value.text = label()
                    d.dismiss()
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }
        parent.addView(row)
        return value
    }

    private fun switch(c: Context, parent: LinearLayout, title: String, on: Boolean, onChange: (Boolean) -> Unit): MaterialSwitch {
        val s = MaterialSwitch(c).apply {
            text = title
            setTextColor(AcnlUi.TEXT)
            isChecked = on
            setOnCheckedChangeListener { _, checked -> onChange(checked) }
        }
        parent.addView(s, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            leftMargin = AcnlUi.dp(c, 10)
        })
        return s
    }

    private fun slider(
        c: Context,
        parent: LinearLayout,
        name: String,
        initial: Int,
        onChange: (Int) -> Unit,
        onDone: (Int) -> Unit
    ) {
        val label = AcnlUi.text(c, "$name  $initial%", 15f, true)
        val s = Slider(c).apply {
            valueFrom = 0f
            valueTo = 100f
            stepSize = 1f
            value = initial.toFloat()
            trackActiveTintList = ColorStateList.valueOf(AcnlUi.GREEN)
            trackInactiveTintList = ColorStateList.valueOf(AcnlUi.BORDER)
            thumbTintList = ColorStateList.valueOf(AcnlUi.GREEN)
            haloTintList = ColorStateList.valueOf(AcnlUi.YELLOW)
            addOnChangeListener { _, v, fromUser ->
                label.text = "$name  ${v.roundToInt()}%"
                if (fromUser) {
                    onChange(v.roundToInt())
                }
            }
            addOnSliderTouchListener(object : Slider.OnSliderTouchListener {
                override fun onStartTrackingTouch(slider: Slider) {}
                override fun onStopTrackingTouch(slider: Slider) {
                    onDone(slider.value.roundToInt())
                }
            })
        }
        parent.addView(label)
        parent.addView(s)
    }
}
