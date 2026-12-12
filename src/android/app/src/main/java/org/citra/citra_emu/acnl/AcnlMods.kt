// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

package org.citra.citra_emu.acnl

import java.io.File
import java.io.InputStream
import java.util.zip.ZipInputStream
import org.json.JSONArray
import org.json.JSONObject

/**
 * The phone's mods, as the PC launcher's mod manager keeps them (citra_qt/acnl/mod_manager.cpp), so a mods folder
 * copied between the two works on both: <user>/mods/<mod>/ laid out like the game's mod folder (romfs/, romfs_ext/,
 * the simple asset folders), an optional mod.json {"name", "version", "author", "description", "requires": [...]},
 * and mods/mods.json {"order": [...], "disabled": [...]}. Load order = list order: a later mod's file goes over an
 * earlier one's. Without a mods folder (a phone set up before the mod manager) the game reads load/mods/<title>/.
 */
class AcnlMods(private val userDir: File) {
    class Mod(
        val folder: String,
        var name: String,
        var version: String = "",
        var author: String = "",
        var description: String = "",
        val needs: MutableList<String> = mutableListOf(),
        var enabled: Boolean = true,
        var hasCode: Boolean = false,
        var files: Int = 0
    )

    val dir = File(userDir, "mods")
    val mods = mutableListOf<Mod>()

    val available: Boolean get() = dir.isDirectory
    val enabledCount: Int get() = mods.count { it.enabled }

    init {
        reload()
    }

    /** Reads the folders and the saved order again (mods added or removed by hand show up) */
    fun reload() {
        mods.clear()
        if (!available) {
            return
        }
        val order = mutableListOf<String>()
        val disabled = mutableSetOf<String>()
        try {
            val o = JSONObject(File(dir, STATE_FILE).readText())
            o.optJSONArray("order")?.let { a -> for (i in 0 until a.length()) order.add(a.getString(i)) }
            o.optJSONArray("disabled")?.let { a -> for (i in 0 until a.length()) disabled.add(a.getString(i)) }
        } catch (e: Exception) {
        }
        val folders = (dir.listFiles() ?: emptyArray())
            .filter { it.isDirectory && looksLikeMod(it) }
            .map { it.name }
            .sortedWith(String.CASE_INSENSITIVE_ORDER)
        // the saved order first, then mods new since (at the end: they go over the others)
        val sorted = order.filter { it in folders }.distinct() + folders.filter { it !in order }
        for (f in sorted) {
            val m = Mod(f, f, enabled = f !in disabled)
            val root = File(dir, f)
            try {
                val o = JSONObject(File(root, INFO_FILE).readText())
                o.optString("name").trim().takeIf { it.isNotEmpty() }?.let { m.name = it }
                m.version = o.optString("version").trim()
                m.author = o.optString("author").trim()
                m.description = o.optString("description").trim()
                o.optJSONArray("requires")?.let { a ->
                    for (i in 0 until a.length()) {
                        a.optString(i).trim().takeIf { it.isNotEmpty() }?.let { m.needs.add(it) }
                    }
                }
            } catch (e: Exception) {
            }
            m.hasCode = CODE_FILES.any { File(root, it).exists() }
            m.files = files(f).size
            mods.add(m)
        }
    }

    private fun save() {
        val o = JSONObject()
        o.put("order", JSONArray(mods.map { it.folder }))
        o.put("disabled", JSONArray(mods.filter { !it.enabled }.map { it.folder }))
        File(dir, STATE_FILE).writeText(o.toString(4))
    }

    fun setEnabled(index: Int, on: Boolean) {
        if (index in mods.indices && mods[index].enabled != on) {
            mods[index].enabled = on
            save()
        }
    }

    /** Moves a mod up (-1) or down (+1) in the load order; false at the list's end */
    fun move(index: Int, delta: Int): Boolean {
        val to = index + delta
        if (index !in mods.indices || to !in mods.indices) {
            return false
        }
        val m = mods[index]
        mods[index] = mods[to]
        mods[to] = m
        save()
        return true
    }

    /** The mod a "requires" entry names (by folder or display name, any case), or -1 when it is not installed */
    fun indexOf(name: String): Int =
        mods.indexOfFirst { it.folder.equals(name, true) || it.name.equals(name, true) }

    /** What the mod at index needs that is not installed or not on (its "requires" entries, as written) */
    fun missing(index: Int): List<String> {
        if (index !in mods.indices) {
            return emptyList()
        }
        return mods[index].needs.filter { val k = indexOf(it); k < 0 || !mods[k].enabled }
    }

    /** The enabled mods that need the mod at index, by display name */
    fun neededBy(index: Int): List<String> {
        if (index !in mods.indices) {
            return emptyList()
        }
        return mods.withIndex()
            .filter { (i, m) -> i != index && m.enabled && m.needs.any { indexOf(it) == index } }
            .map { it.value.name }
    }

    /** For the mod at index: the other enabled mods that change files it changes too, as "name (N files, X wins)" */
    fun shared(index: Int): List<String> {
        if (index !in mods.indices || !mods[index].enabled) {
            return emptyList()
        }
        val own = files(mods[index].folder).toHashSet()
        val out = mutableListOf<String>()
        for ((i, m) in mods.withIndex()) {
            if (i == index || !m.enabled) {
                continue
            }
            val n = files(m.folder).count { it in own }
            if (n > 0) {
                out.add("${m.name} ($n file${if (n == 1) "" else "s"}, ${if (i > index) m.name else mods[index].name} wins)")
            }
        }
        return out
    }

    /** The enabled mods' folders, in load order, as the game's file layer names them ("/mods/<folder>/") */
    fun activeNativeDirs(): Array<String> =
        mods.filter { it.enabled }.map { "/" + File(dir, it.folder).relativeTo(userDir).invariantSeparatorsPath + "/" }
            .toTypedArray()

    fun remove(index: Int): Boolean {
        if (index !in mods.indices) {
            return false
        }
        val ok = File(dir, mods[index].folder).deleteRecursively()
        reload()
        save()
        return ok
    }

    /** What adding a mod came to */
    sealed class Added {
        class Done(val folder: String) : Added()
        class Exists(val folder: String) : Added()
        class Failed(val why: String) : Added()
    }

    /** A mod from a folder on the phone (that folder, or the one folder in it). replace: one of that name goes */
    fun addFolder(source: File, replace: Boolean): Added {
        val root = modRoot(source) ?: return notAMod()
        return install(root, folderName(root.name), replace) { target -> root.copyRecursively(target, true) }
    }

    /** A mod from a .zip (its files at the top, or inside one folder in it), named after the zip unless that folder */
    fun addZip(zipName: String, open: () -> InputStream?, replace: Boolean): Added {
        if (!available && !dir.mkdirs()) {
            return Added.Failed("Could not make the mods folder.")
        }
        val unpacked = File(dir, ".adding-${System.currentTimeMillis()}")
        try {
            val input = open() ?: return Added.Failed("Could not open $zipName.")
            input.use { unzip(it, unpacked) }
            val root = modRoot(unpacked) ?: return notAMod()
            val name = folderName(if (root == unpacked) zipName.substringBeforeLast('.') else root.name)
            return install(root, name, replace) { target -> root.copyRecursively(target, true) }
        } catch (e: Exception) {
            return Added.Failed("Could not unpack $zipName: ${e.message}")
        } finally {
            unpacked.deleteRecursively()
        }
    }

    private fun install(root: File, name: String, replace: Boolean, copy: (File) -> Boolean): Added {
        if (!available && !dir.mkdirs()) {
            return Added.Failed("Could not make the mods folder.")
        }
        val target = File(dir, name)
        if (root.canonicalPath == target.canonicalPath) {
            return Added.Failed("That folder is already in the mods folder.")
        }
        if (target.exists()) {
            if (!replace) {
                return Added.Exists(name)
            }
            if (!target.deleteRecursively()) {
                return Added.Failed("Could not replace \"$name\".")
            }
        }
        val ok = try {
            copy(target)
        } catch (e: Exception) {
            false
        }
        if (!ok) {
            target.deleteRecursively()
            return Added.Failed("Could not copy the mod into the mods folder.")
        }
        reload()
        save()
        return Added.Done(name)
    }

    /**
     * A phone set up before the mod manager has one merged folder (load/mods/<title>/): it becomes a mod in the new
     * mods folder, so nothing is lost. Nothing happens when the mods folder is there already.
     */
    fun adoptOldFolder() {
        if (available) {
            return
        }
        val old = File(userDir, "load/mods/$TITLE")
        if (!old.isDirectory || (old.list()?.isEmpty() != false)) {
            return
        }
        if (!dir.mkdirs()) {
            return
        }
        val target = File(dir, "Vins Additions")
        if (!old.renameTo(target)) {
            old.copyRecursively(target, true)
            old.deleteRecursively()
        }
        if (!File(target, INFO_FILE).exists()) {
            File(target, INFO_FILE).writeText(
                JSONObject().put("name", "Vins Additions").put("description", "The mods this phone had before the mod manager.")
                    .toString(4)
            )
        }
        reload()
        save()
    }

    private fun files(folder: String): List<String> {
        val out = mutableListOf<String>()
        val base = File(dir, folder)
        for (part in listOf("romfs", "romfs_ext")) {
            val root = File(base, part)
            root.walkTopDown().filter { it.isFile }.forEach { out.add(it.relativeTo(root).invariantSeparatorsPath.lowercase()) }
        }
        // its simple asset folders, as the game files they are read as
        for ((assetFolder, at) in ASSET_FOLDERS) {
            val root = File(base, assetFolder)
            root.walkTopDown().filter { it.isFile }
                .forEach { out.add((at.substring(1) + it.relativeTo(root).invariantSeparatorsPath).lowercase()) }
        }
        return out
    }

    private fun notAMod() = Added.Failed(
        "That is not a mod: it has no romfs, exefs or asset folder (Furniture, Clothing, Villagers, Animations) and no " +
            "code.ips, at its top or inside the one folder in it."
    )

    companion object {
        const val TITLE = "0004000000198E00"
        private const val STATE_FILE = "mods.json"
        private const val INFO_FILE = "mod.json"
        private val CODE_FILES = listOf("code.ips", "code.bps", "exefs/code.ips", "exefs/code.bps", "exheader.bin")
        /** The mod's simple asset folders and the game folder each is read as (core/arm/recomp/os/os_paths.cpp) */
        private val ASSET_FOLDERS = listOf(
            "Furniture" to "/Item/Model/Custom/",
            "Clothing" to "/Item/Model/Custom/",
            "Villagers" to "/Npc/Custom/",
            "Animations" to "/Vins/Anim/"
        )

        /** What makes a folder a mod: any of the things the game loads from one (textures/: a texture pack) */
        fun looksLikeMod(folder: File): Boolean =
            listOf("romfs", "romfs_ext", "exefs", "code.ips", "code.bps", "exheader.bin", "textures").any { File(folder, it).exists() } ||
                ASSET_FOLDERS.any { File(folder, it.first).isDirectory }

        /** The mod's own folder in something picked or unpacked: that folder itself, or the one folder inside it */
        fun modRoot(folder: File): File? {
            if (looksLikeMod(folder)) {
                return folder
            }
            val inside = folder.listFiles()?.filter { it.isDirectory } ?: return null
            return if (inside.size == 1 && looksLikeMod(inside[0])) inside[0] else null
        }

        /** A folder name that is safe on disk, from a mod's or a file's name */
        fun folderName(name: String): String {
            val clean = name.map { if (it in "<>:\"/\\|?*" || it.code < 0x20) '_' else it }.joinToString("").trim().trimEnd('.')
            return clean.ifEmpty { "Mod" }
        }

        private fun unzip(input: InputStream, to: File) {
            val base = to.canonicalFile
            ZipInputStream(input).use { zip ->
                while (true) {
                    val e = zip.nextEntry ?: break
                    val out = File(base, e.name).canonicalFile
                    if (!out.path.startsWith(base.path + File.separator)) {
                        continue // (a name that would land outside the folder)
                    }
                    if (e.isDirectory) {
                        out.mkdirs()
                    } else {
                        out.parentFile?.mkdirs()
                        out.outputStream().use { zip.copyTo(it) }
                    }
                }
            }
        }
    }
}
