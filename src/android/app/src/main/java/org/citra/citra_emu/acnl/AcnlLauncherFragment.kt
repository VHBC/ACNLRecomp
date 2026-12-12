// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

package org.citra.citra_emu.acnl

import android.app.DatePickerDialog
import android.app.TimePickerDialog
import android.net.Uri
import android.os.Bundle
import android.view.Gravity
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.fragment.app.Fragment
import androidx.fragment.app.activityViewModels
import androidx.lifecycle.lifecycleScope
import androidx.navigation.fragment.findNavController
import androidx.preference.PreferenceManager
import com.google.android.material.button.MaterialButton
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.materialswitch.MaterialSwitch
import java.io.File
import java.time.Instant
import java.time.LocalDateTime
import java.time.ZoneId
import java.time.format.DateTimeFormatter
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.serialization.decodeFromString
import kotlinx.serialization.encodeToString
import kotlinx.serialization.json.Json
import org.citra.citra_emu.CitraApplication
import org.citra.citra_emu.HomeNavigationDirections
import org.citra.citra_emu.NativeLibrary
import org.citra.citra_emu.features.settings.model.IntSetting
import org.citra.citra_emu.features.settings.model.StringSetting
import org.citra.citra_emu.features.settings.ui.SettingsActivity
import org.citra.citra_emu.features.settings.utils.SettingsFile
import org.citra.citra_emu.model.Game
import org.citra.citra_emu.utils.GameHelper
import org.citra.citra_emu.utils.GameIconUtils
import org.citra.citra_emu.viewmodel.HomeViewModel

/**
 * The home screen in place of Azahar's game list, like the PC launcher (citra_qt/acnl/launcher.cpp): the game, Play,
 * the towns (save library), and the options a start uses. Azahar's own screens stay under Options.
 */
class AcnlLauncherFragment : Fragment() {
    private val homeViewModel: HomeViewModel by activityViewModels()

    private var library: SaveLibrary? = null
    private var game: Game? = null
    private var debugUsable = false

    private lateinit var content: LinearLayout
    private lateinit var icon: ImageView
    private lateinit var playButton: MaterialButton
    private lateinit var playTown: TextView
    private lateinit var gameText: TextView
    private lateinit var towns: LinearLayout
    private lateinit var rateValue: TextView
    private lateinit var motionValue: TextView
    private lateinit var clockValue: TextView
    private lateinit var debugSwitch: MaterialSwitch
    private lateinit var modsButton: MaterialButton
    private var modsText = "Mods"

    private val pickGame = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
        if (uri != null) {
            useGameFile(uri)
        }
    }
    private val pickImport = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri: Uri? ->
        if (uri != null) {
            AcnlUi.askName(requireContext(), "Name the imported town", "Imported save") { name ->
                withLibrary { lib ->
                    val path = File(NativeLibrary.getNativePath(uri))
                    if (lib.importFrom(path, name) == null) {
                        toast("No New Leaf save there (looked for garden_plus.dat).")
                    }
                }
            }
        }
    }

    override fun onCreateView(inflater: LayoutInflater, container: ViewGroup?, savedInstanceState: Bundle?): View {
        val c = requireContext()
        content = LinearLayout(c).apply { orientation = LinearLayout.VERTICAL }
        val scroll = ScrollView(c).apply {
            setBackgroundColor(AcnlUi.BG)
            isFillViewport = true
            addView(content)
        }
        buildHeader()
        buildTowns()
        buildOptions()
        buildMore()
        ViewCompat.setOnApplyWindowInsetsListener(scroll) { _, insets ->
            val bars = insets.getInsets(
                WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout()
            )
            val p = AcnlUi.dp(c, 16)
            // the bottom navigation bar of the home screen sits over the end of the page
            content.setPadding(p + bars.left, p + bars.top, p + bars.right, p + bars.bottom + AcnlUi.dp(c, 88))
            insets
        }
        return scroll
    }

    override fun onViewCreated(view: View, savedInstanceState: Bundle?) {
        homeViewModel.setNavigationVisibility(visible = true, animated = true)
        homeViewModel.setStatusBarShadeVisibility(visible = true)
    }

    override fun onResume() {
        super.onResume()
        refresh()
    }

    private fun buildHeader() {
        val c = requireContext()
        icon = ImageView(c)
        val titles = LinearLayout(c).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(AcnlUi.dp(c, 14), 0, 0, 0)
            addView(AcnlUi.text(c, "Animal Crossing: New Leaf", 22f, true))
            addView(AcnlUi.text(c, "Welcome amiibo  ·  recompiled for Android", 13f, color = AcnlUi.SUBTLE))
        }
        val header = LinearLayout(c).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(icon, LinearLayout.LayoutParams(AcnlUi.dp(c, 72), AcnlUi.dp(c, 72)))
            addView(titles)
        }
        content.addView(header)

        playButton = AcnlUi.button(c, "Play") { play() }.apply {
            textSize = 22f
            minHeight = AcnlUi.dp(c, 64)
        }
        content.addView(
            playButton,
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                topMargin = AcnlUi.dp(c, 18)
            }
        )
        playTown = AcnlUi.text(c, "", 14f, color = AcnlUi.SUBTLE).apply { gravity = Gravity.CENTER_HORIZONTAL }
        content.addView(playTown)

        gameText = AcnlUi.text(c, "Looking for the game…", 13f, color = AcnlUi.SUBTLE)
        val change = AcnlUi.text(c, "Change game file", 13f, true, AcnlUi.GREEN).apply {
            setPadding(AcnlUi.dp(c, 12), AcnlUi.dp(c, 8), 0, AcnlUi.dp(c, 8))
            setOnClickListener { pickGame.launch(arrayOf("*/*")) }
        }
        val gameRow = LinearLayout(c).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(gameText, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            addView(change)
        }
        content.addView(gameRow)
    }

    private fun buildTowns() {
        val c = requireContext()
        val card = AcnlUi.card(c)
        card.addView(AcnlUi.heading(c, "Towns"))
        card.addView(
            AcnlUi.text(c, "Tap a town to play it; hold it to rename, copy or delete it.", 13f, color = AcnlUi.SUBTLE)
        )
        towns = LinearLayout(c).apply { orientation = LinearLayout.VERTICAL }
        card.addView(towns)
        val newTown = AcnlUi.button(c, "New town", AcnlUi.YELLOW, AcnlUi.TEXT) {
            AcnlUi.askName(c, "New town", "New town") { name -> withLibrary { it.create(name) } }
        }
        val importButton = AcnlUi.button(c, "Import save", AcnlUi.YELLOW, AcnlUi.TEXT) { pickImport.launch(null) }
        card.addView(AcnlUi.sideBySide(c, newTown, importButton))
        content.addView(card)
    }

    private fun buildOptions() {
        val c = requireContext()
        val a = requireActivity()
        val card = AcnlUi.card(c)
        card.addView(AcnlUi.heading(c, "Options"))
        val (rateRow, rate) = AcnlUi.optionRow(c, "Frame rate") {
            AcnlUi.chooseRate(a) { rateValue.text = AcnlUi.rateText(a) }
        }
        rateValue = rate
        card.addView(rateRow)
        val (motionRow, motion) = AcnlUi.optionRow(c, "Motion") {
            AcnlUi.chooseMotion(a) { motionValue.text = AcnlUi.motionText() }
        }
        motionValue = motion
        card.addView(motionRow)
        val (clockRow, clock) = AcnlUi.optionRow(c, "Game clock") { chooseClock() }
        clockValue = clock
        card.addView(clockRow)
        debugSwitch = MaterialSwitch(c).apply {
            text = "Debug mode (the mod's Debug tab)"
            setTextColor(AcnlUi.TEXT)
            setOnCheckedChangeListener { _, on -> AcnlOptions.debugMode = on }
        }
        card.addView(
            debugSwitch,
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                leftMargin = AcnlUi.dp(c, 10)
            }
        )
        content.addView(card)
    }

    private fun buildMore() {
        val c = requireContext()
        val card = AcnlUi.card(c)
        val settings = AcnlUi.button(c, "Game settings") {
            AcnlSettingsDialog().show(childFragmentManager, "acnl_settings")
        }
        val emulator = AcnlUi.button(c, "Emulator settings", AcnlUi.YELLOW, AcnlUi.TEXT) {
            SettingsActivity.launch(requireContext(), SettingsFile.FILE_NAME_CONFIG, "")
        }
        card.addView(AcnlUi.sideBySide(c, settings, emulator))
        // the mods in ACNL/mods (the PC launcher's mod manager, the same folders and lists)
        modsButton = AcnlUi.button(c, modsText, AcnlUi.YELLOW, AcnlUi.TEXT) {
            AcnlModsDialog().show(childFragmentManager, "acnl_mods")
        }
        card.addView(
            modsButton,
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        )
        content.addView(card)
    }

    /** The Mods window closed: the count on its button again */
    fun modsChanged() {
        refresh()
    }

    private fun modsLabel(): String = try {
        val mods = AcnlMods(AcnlBoot.userDir()).also { it.adoptOldFolder() }
        if (mods.mods.isEmpty()) "Mods" else "Mods (${mods.enabledCount} of ${mods.mods.size} on)"
    } catch (e: Exception) {
        "Mods"
    }

    /** Loads the towns, finds the game and reads the clock (off the main thread), then shows them */
    private fun refresh() {
        viewLifecycleOwner.lifecycleScope.launch(Dispatchers.IO) {
            val lib = try {
                val dir = AcnlBoot.userDir()
                if (dir.isDirectory) SaveLibrary(dir) else null
            } catch (e: Exception) {
                null
            }
            val found = try {
                findGame()
            } catch (e: Exception) {
                null
            }
            val usable = try {
                lib != null && AcnlBoot.debugUsable()
            } catch (e: Exception) {
                false
            }
            try {
                SettingsFile.readFile(SettingsFile.FILE_NAME_CONFIG)
            } catch (e: Exception) {
            }
            val mods = if (lib != null) modsLabel() else "Mods"
            withContext(Dispatchers.Main) {
                if (_viewGone()) {
                    return@withContext
                }
                library = lib
                game = found
                debugUsable = usable
                modsText = mods
                modsButton.text = mods
                showAll()
            }
        }
    }

    private fun _viewGone(): Boolean = view == null || !isAdded

    private fun showAll() {
        val a = requireActivity()
        val g = game
        if (g != null) {
            GameIconUtils.loadGameIcon(a, g, icon)
            gameText.text = g.filename.ifEmpty { g.title }
        } else {
            gameText.text = "Game file not found yet: choose it"
        }
        rateValue.text = AcnlUi.rateText(a)
        motionValue.text = AcnlUi.motionText()
        clockValue.text = clockText()
        debugSwitch.isEnabled = debugUsable
        debugSwitch.isChecked = debugUsable && AcnlOptions.debugMode
        showTowns()
    }

    private fun showTowns() {
        val c = requireContext()
        towns.removeAllViews()
        val lib = library
        if (lib == null) {
            playTown.text = "Set up the emulator's user folder first (Options)."
            return
        }
        val active = lib.find(lib.activeId)
        playTown.text = if (active != null) "Town: ${active.name}" else "A new town (none yet)"
        if (lib.slots.isEmpty()) {
            towns.addView(AcnlUi.text(c, "No towns yet. Play makes a new one, or import a save.", 14f))
        }
        for (s in lib.slots.sortedByDescending { it.lastPlayed }) {
            val inUse = s.id == lib.activeId
            val row = LinearLayout(c).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                val p = AcnlUi.dp(c, 12)
                setPadding(p, p, p, p)
                background = if (inUse) {
                    AcnlUi.pressable(c, AcnlUi.rounded(c, AcnlUi.YELLOW, AcnlUi.GREEN, 12))
                } else {
                    AcnlUi.pressable(c)
                }
                isClickable = true
                val texts = LinearLayout(c).apply {
                    orientation = LinearLayout.VERTICAL
                    addView(AcnlUi.text(c, s.name, 16f, true))
                    addView(AcnlUi.text(c, lastPlayed(s), 13f, color = AcnlUi.SUBTLE))
                }
                addView(texts, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
                if (inUse) {
                    addView(AcnlUi.text(c, "In use", 14f, true, AcnlUi.GREEN))
                }
                setOnClickListener {
                    if (!inUse) {
                        withLibrary { it.activate(s.id) }
                    }
                }
                setOnLongClickListener {
                    townMenu(s)
                    true
                }
            }
            towns.addView(
                row,
                LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    topMargin = AcnlUi.dp(c, 6)
                }
            )
        }
    }

    private fun lastPlayed(s: SaveLibrary.Slot): String = try {
        if (s.lastPlayed.isEmpty()) {
            "Not played yet"
        } else {
            "Last played " + LocalDateTime.parse(s.lastPlayed).format(DateTimeFormatter.ofPattern("d MMM yyyy, HH:mm"))
        }
    } catch (e: Exception) {
        ""
    }

    private fun townMenu(s: SaveLibrary.Slot) {
        val c = requireContext()
        MaterialAlertDialogBuilder(c)
            .setTitle(s.name)
            .setItems(arrayOf("Play this town", "Rename", "Make a copy", "Delete")) { _, which ->
                when (which) {
                    0 -> withLibrary({ play() }) { it.activate(s.id) }
                    1 -> AcnlUi.askName(c, "Rename town", s.name) { name ->
                        withLibrary { lib ->
                            if (!lib.rename(s.id, name)) {
                                toast("Could not rename it.")
                            }
                        }
                    }
                    2 -> AcnlUi.askName(c, "Name the copy", "${s.name} copy") { name ->
                        withLibrary { lib ->
                            if (lib.duplicate(s.id, name) == null) {
                                toast("Could not copy it.")
                            }
                        }
                    }
                    3 -> deleteTown(s)
                }
            }
            .show()
    }

    private fun deleteTown(s: SaveLibrary.Slot) {
        val lib = library ?: return
        if (s.id == lib.activeId) {
            MaterialAlertDialogBuilder(requireContext())
                .setMessage("This town is in use. Tap another one first, then delete this one.")
                .setPositiveButton(android.R.string.ok, null)
                .show()
            return
        }
        MaterialAlertDialogBuilder(requireContext())
            .setTitle("Delete ${s.name}?")
            .setMessage("Its folder is deleted. The newest backups stay in acnl_saves/_backups.")
            .setPositiveButton("Delete") { _, _ -> withLibrary { it.remove(s.id) } }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    /** A change to the towns, off the main thread; then the list again (and next, if given) */
    private fun withLibrary(next: (() -> Unit)? = null, action: (SaveLibrary) -> Unit) {
        val lib = library ?: return
        viewLifecycleOwner.lifecycleScope.launch(Dispatchers.IO) {
            try {
                action(lib)
            } catch (e: Exception) {
                toast("That did not work: ${e.message}")
            }
            withContext(Dispatchers.Main) {
                if (!_viewGone()) {
                    showTowns()
                    next?.invoke()
                }
            }
        }
    }

    private fun toast(message: String) {
        val c = CitraApplication.appContext
        view?.post { Toast.makeText(c, message, Toast.LENGTH_LONG).show() }
    }

    private fun play() {
        val g = game
        if (g == null) {
            pickGame.launch(arrayOf("*/*"))
            return
        }
        findNavController().navigate(HomeNavigationDirections.actionGlobalEmulationActivity(g))
    }

    /** The game: the one chosen here, else New Leaf in the emulator's game list (scanned again if need be) */
    private fun findGame(): Game? {
        val prefs = PreferenceManager.getDefaultSharedPreferences(CitraApplication.appContext)
        val cached = prefs.getStringSet(GameHelper.KEY_GAMES, emptySet()).orEmpty().mapNotNull {
            try {
                Json.decodeFromString<Game>(it)
            } catch (e: Exception) {
                null
            }
        }
        val stored = try {
            if (AcnlOptions.gamePath.isEmpty()) null else Json.decodeFromString<Game>(AcnlOptions.gamePath)
        } catch (e: Exception) {
            null
        }
        if (stored != null && gameFileExists(stored)) {
            return stored
        }
        cached.firstOrNull { it.titleId == ACNL_TITLE }?.let { return it }
        return try {
            GameHelper.getGames().firstOrNull { it.titleId == ACNL_TITLE }
        } catch (e: Exception) {
            null
        }
    }

    /** "!" + a path (all-files access), or a content URI (taken as there) */
    private fun gameFileExists(g: Game): Boolean =
        if (g.path.startsWith("!")) File(g.path.substring(1)).isFile else g.path.isNotEmpty()

    private fun useGameFile(uri: Uri) {
        viewLifecycleOwner.lifecycleScope.launch(Dispatchers.IO) {
            val g = try {
                GameHelper.getGame(uri, false, false, Game.MediaType.GAME_CARD)
            } catch (e: Exception) {
                null
            }
            withContext(Dispatchers.Main) {
                if (g == null || !g.valid) {
                    toast("That file is not a game the emulator can read.")
                    return@withContext
                }
                if (g.titleId != ACNL_TITLE) {
                    toast("That is not New Leaf - Welcome amiibo (USA): the recompiled code is for that one.")
                }
                AcnlOptions.gamePath = Json.encodeToString(g)
                game = g
                if (!_viewGone()) {
                    showAll()
                }
            }
        }
    }

    private fun clockText(): String =
        if (IntSetting.INIT_CLOCK.int == 1) {
            val t = StringSetting.INIT_TIME.string.toLongOrNull() ?: 0L
            "Starts at " + format(t) + " every launch"
        } else {
            "Runs with the phone's clock"
        }

    private fun format(epoch: Long): String =
        LocalDateTime.ofInstant(Instant.ofEpochSecond(epoch), ZoneId.systemDefault())
            .format(DateTimeFormatter.ofPattern("EEE d MMM yyyy, HH:mm"))

    private fun chooseClock() {
        val c = requireContext()
        MaterialAlertDialogBuilder(c)
            .setTitle("Game clock")
            .setItems(arrayOf("Run with the phone's clock", "Start at a set time every launch…")) { _, which ->
                if (which == 0) {
                    saveClock(0, null)
                } else {
                    val start = if (IntSetting.INIT_CLOCK.int == 1) {
                        LocalDateTime.ofInstant(
                            Instant.ofEpochSecond(StringSetting.INIT_TIME.string.toLongOrNull() ?: 0L),
                            ZoneId.systemDefault()
                        )
                    } else {
                        LocalDateTime.now()
                    }
                    DatePickerDialog(c, { _, y, m, d ->
                        TimePickerDialog(c, { _, h, min ->
                            val at = LocalDateTime.of(y, m + 1, d, h, min)
                            saveClock(1, at.atZone(ZoneId.systemDefault()).toEpochSecond())
                        }, start.hour, start.minute, true).show()
                    }, start.year, start.monthValue - 1, start.dayOfMonth).show()
                }
            }
            .show()
    }

    /** Azahar's own clock settings (System: init_clock, init_time), read at the next start */
    private fun saveClock(mode: Int, epoch: Long?) {
        IntSetting.INIT_CLOCK.int = mode
        if (epoch != null) {
            StringSetting.INIT_TIME.string = epoch.toString()
        }
        clockValue.text = clockText()
        viewLifecycleOwner.lifecycleScope.launch(Dispatchers.IO) {
            SettingsFile.saveFile(SettingsFile.FILE_NAME_CONFIG, IntSetting.INIT_CLOCK)
            if (epoch != null) {
                SettingsFile.saveFile(SettingsFile.FILE_NAME_CONFIG, StringSetting.INIT_TIME)
            }
        }
    }

    companion object {
        /** Animal Crossing: New Leaf - Welcome amiibo (USA), the game this build is recompiled from */
        const val ACNL_TITLE = 0x0004000000198E00L
    }
}
