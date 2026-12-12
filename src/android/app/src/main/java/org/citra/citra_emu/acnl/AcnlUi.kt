// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

package org.citra.citra_emu.acnl

import android.app.Activity
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.util.TypedValue
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import com.google.android.material.button.MaterialButton
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import kotlin.math.roundToInt

/** The launcher's and game menu's look: the PC build's colours (cream panels, leaf green, the menu's yellow). */
object AcnlUi {
    val BG = Color.parseColor("#FBF4DC")
    val CARD = Color.parseColor("#FFFDF4")
    val BORDER = Color.parseColor("#E6D6A3")
    val GREEN = Color.parseColor("#5AA83C")
    val YELLOW = Color.parseColor("#F6E3A1")
    val TEXT = Color.parseColor("#5C4A2E")
    val SUBTLE = Color.parseColor("#8C7853")

    fun dp(c: Context, v: Int): Int = (v * c.resources.displayMetrics.density).roundToInt()

    fun rounded(c: Context, fill: Int, stroke: Int = 0, radius: Int = 18): GradientDrawable =
        GradientDrawable().apply {
            setColor(fill)
            cornerRadius = dp(c, radius).toFloat()
            if (stroke != 0) {
                setStroke(dp(c, 2), stroke)
            }
        }

    /** A rounded panel; its children go in it top to bottom */
    fun card(c: Context): LinearLayout = LinearLayout(c).apply {
        orientation = LinearLayout.VERTICAL
        background = rounded(c, CARD, BORDER)
        val p = dp(c, 16)
        setPadding(p, p, p, p)
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(c, 14) }
    }

    fun text(c: Context, s: String, sp: Float = 15f, bold: Boolean = false, color: Int = TEXT): TextView =
        TextView(c).apply {
            text = s
            setTextSize(TypedValue.COMPLEX_UNIT_SP, sp)
            setTextColor(color)
            if (bold) {
                setTypeface(typeface, Typeface.BOLD)
            }
        }

    fun heading(c: Context, s: String): TextView =
        text(c, s, 18f, true).apply { setPadding(0, 0, 0, dp(c, 6)) }

    fun button(
        c: Context,
        s: String,
        fill: Int = GREEN,
        textColor: Int = Color.WHITE,
        onClick: () -> Unit
    ): MaterialButton = MaterialButton(c).apply {
        text = s
        isAllCaps = false
        setTextColor(textColor)
        backgroundTintList = ColorStateList.valueOf(fill)
        cornerRadius = dp(c, 22)
        setOnClickListener { onClick() }
    }

    /** The touch feedback for a tappable row */
    fun pressable(c: Context, normal: GradientDrawable? = null): RippleDrawable =
        RippleDrawable(ColorStateList.valueOf(YELLOW), normal, rounded(c, Color.WHITE, radius = 12))

    /** A tappable row: a bold title, and its value under it */
    fun optionRow(c: Context, title: String, onClick: () -> Unit): Pair<LinearLayout, TextView> {
        val value = text(c, "", 14f, color = SUBTLE)
        val row = LinearLayout(c).apply {
            orientation = LinearLayout.VERTICAL
            val p = dp(c, 10)
            setPadding(p, p, p, p)
            background = pressable(c)
            isClickable = true
            isFocusable = true
            addView(text(c, title, 16f, true))
            addView(value)
            setOnClickListener { onClick() }
        }
        return row to value
    }

    /** Views side by side, sharing the width */
    fun sideBySide(c: Context, vararg views: View): LinearLayout = LinearLayout(c).apply {
        orientation = LinearLayout.HORIZONTAL
        for ((i, v) in views.withIndex()) {
            addView(
                v,
                LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                    if (i > 0) {
                        marginStart = dp(c, 8)
                    }
                }
            )
        }
    }

    /** Asks for a name (a town's), then hands it on */
    fun askName(c: Context, title: String, initial: String, onName: (String) -> Unit) {
        val edit = EditText(c).apply {
            setText(initial)
            setSelectAllOnFocus(true)
            isSingleLine = true
        }
        val box = FrameLayout(c).apply {
            val p = dp(c, 20)
            setPadding(p, dp(c, 8), p, 0)
            addView(edit)
        }
        MaterialAlertDialogBuilder(c)
            .setTitle(title)
            .setView(box)
            .setPositiveButton(android.R.string.ok) { _, _ ->
                val name = edit.text.toString().trim()
                if (name.isNotEmpty()) {
                    onName(name)
                }
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
        edit.requestFocus()
    }

    fun rateText(a: Activity): String = AcnlOptions.rateLabel(a, AcnlOptions.frameRate)

    fun chooseRate(a: Activity, onChosen: () -> Unit) {
        val rates = listOf(0) + AcnlOptions.displayRates(a)
        val labels = rates.map { AcnlOptions.rateLabel(a, it) }.toTypedArray()
        MaterialAlertDialogBuilder(a)
            .setTitle("Frame rate (from the next start)")
            .setSingleChoiceItems(labels, rates.indexOf(AcnlOptions.frameRate).coerceAtLeast(0)) { d, which ->
                AcnlOptions.frameRate = rates[which]
                d.dismiss()
                onChosen()
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    fun motionText(): String =
        if (AcnlOptions.smooth) "Smooth (a frame or two behind)" else "Predicted (no delay, can overshoot)"

    /** The frames between the game's 30 steps a second; live */
    fun chooseMotion(a: Activity, onChosen: () -> Unit) {
        val labels = arrayOf("Smooth (a frame or two behind)", "Predicted (no delay, can overshoot)")
        MaterialAlertDialogBuilder(a)
            .setTitle("Motion")
            .setSingleChoiceItems(labels, if (AcnlOptions.smooth) 0 else 1) { d, which ->
                AcnlOptions.smooth = which == 0
                org.citra.citra_emu.NativeLibrary.acnlSetInterpolate(AcnlOptions.smooth)
                d.dismiss()
                onChosen()
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }
}
