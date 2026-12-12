// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

package org.citra.citra_emu.acnl

import java.io.File
import java.io.FileOutputStream
import java.io.InputStream
import java.time.LocalDateTime
import java.time.format.DateTimeFormatter
import org.citra.citra_emu.utils.Log
import org.json.JSONArray
import org.json.JSONObject

/**
 * The towns: complete New Leaf saves (the game's save folder with the mod's files, its format file and its extdata)
 * in <user>/acnl_saves/<name> - <id>/{save/, save.metadata, extdata/}, listed in library.json. The same layout and file
 * as the PC launcher's (citra_qt/acnl/save_library.cpp), so a town folder copied between PC and phone just works.
 * One town is active: the game reads and writes its folder in place (FileSys::SetAcnlSaveRedirect).
 */
class SaveLibrary(private val userDir: File) {
    class Slot(val id: String, var name: String, val created: String, var lastPlayed: String)

    val root = File(userDir, "acnl_saves")
    private val card = File(userDir, "sdmc/Nintendo 3DS/$ZEROS/$ZEROS")
    private val liveData = File(card, "title/00040000/00198e00/data/00000001")
    private val liveMeta = File(card, "title/00040000/00198e00/data/00000001.metadata")
    private val liveExt = File(card, "extdata/00000000/0000198E")

    val slots = mutableListOf<Slot>()
    var activeId = ""
        private set

    init {
        root.mkdirs()
        load()
        adoptFolders()
        // a save on the emulated SD card (from before the library, or copied there): a town of its own, then off the
        // SD card into the backups, as the PC launcher does
        if (File(liveData, "garden_plus.dat").exists()) {
            importLive()
        }
        pickActive()
    }

    fun find(id: String): Slot? = slots.firstOrNull { it.id == id }

    fun slotDir(id: String): File {
        val s = find(id)
        return if (s != null) folderFor(s.name, id) else File(root, id)
    }

    /** A path the emulator takes ("/acnl_saves/..." from the user folder; folders end in '/') */
    fun nativePath(f: File, dir: Boolean): String =
        "/" + f.relativeTo(userDir).invariantSeparatorsPath + if (dir) "/" else ""

    /** Before the game starts: the active town (a new empty one if there is none), backed up; its folders. */
    fun prepareForPlay(): Triple<File, File, File> {
        if (find(activeId) == null) {
            val s = Slot(newId(), "New town", now(), "")
            folderFor(s.name, s.id).mkdirs()
            slots.add(s)
            activeId = s.id
        }
        val dir = slotDir(activeId)
        val meta = File(dir, "save.metadata")
        // a save without its format file (from a backup tool) would look unformatted, and the game would format it
        if (File(dir, "save/garden_plus.dat").exists() && !meta.exists()) {
            meta.writeBytes(DEFAULT_METADATA)
        }
        backupSlot(activeId)
        find(activeId)?.lastPlayed = now()
        write()
        return Triple(File(dir, "save"), meta, File(dir, "extdata"))
    }

    /** A new empty town (the game makes it on the next Play), made the active one */
    fun create(name: String): String {
        val s = Slot(newId(), name.trim().ifEmpty { "New town" }, now(), "")
        folderFor(s.name, s.id).mkdirs()
        slots.add(s)
        activeId = s.id
        write()
        return s.id
    }

    fun activate(id: String): Boolean {
        if (find(id) == null) {
            return false
        }
        activeId = id
        write()
        return true
    }

    fun rename(id: String, name: String): Boolean {
        val s = find(id) ?: return false
        val n = name.trim()
        if (n.isEmpty()) {
            return false
        }
        val from = slotDir(id)
        val to = folderFor(n, id)
        if (from != to && from.exists() && !from.renameTo(to)) {
            return false
        }
        s.name = n
        write()
        return true
    }

    fun duplicate(id: String, name: String): String? {
        find(id) ?: return null
        val newId = newId()
        val to = folderFor(name, newId)
        if (!copyTree(slotDir(id), to)) {
            to.deleteRecursively()
            return null
        }
        slots.add(Slot(newId, name.trim().ifEmpty { "Copy" }, now(), ""))
        write()
        return newId
    }

    /** Deletes a town that is not in use (its newest backups stay in _backups) */
    fun remove(id: String): Boolean {
        if (id == activeId) {
            return false
        }
        val s = find(id) ?: return true
        slotDir(id).deleteRecursively()
        slots.remove(s)
        write()
        return true
    }

    /** A new town from the save found at or below path (an emulator's folder, an SD card dump, a backup). */
    fun importFrom(path: File, name: String): String? {
        val folder = findSaveFolder(path) ?: return null
        val id = newId()
        val finalName = name.trim().ifEmpty { "Imported save" }
        val dir = folderFor(finalName, id)
        val save = File(dir, "save")
        save.mkdirs()
        // the save folder's files (its subfolders are other copies, not the game's)
        for (f in folder.listFiles().orEmpty()) {
            if (f.isFile) {
                try {
                    f.copyTo(File(save, f.name), overwrite = true)
                } catch (e: Exception) {
                    dir.deleteRecursively()
                    return null
                }
            }
        }
        // in an emulator's SD card layout: the folder's format file, and the game's extdata
        val meta = File(folder.path + ".metadata")
        if (meta.isFile) {
            meta.copyTo(File(dir, "save.metadata"), overwrite = true)
        }
        val ext = folder.parentFile?.parentFile?.parentFile?.parentFile?.parentFile
            ?.let { File(it, "extdata/00000000/0000198E") }
        if (ext != null && ext.isDirectory) {
            copyTree(ext, File(dir, "extdata"))
        }
        slots.add(Slot(id, finalName, now(), ""))
        write()
        return id
    }

    private fun folderFor(name: String, id: String) = File(root, "${safeName(name)} - $id")

    private fun newId(): String {
        val base = stamp("yyyyMMdd-HHmmss")
        var id = base
        var k = 2
        while (find(id) != null || slotDir(id).exists()) {
            id = "$base-$k"
            k++
        }
        return id
    }

    private fun load() {
        // library.json, or (it is missing or damaged) the one a write was making when it stopped
        val o = listOf("library.json", "library.json.new").firstNotNullOfOrNull { name ->
            val f = File(root, name)
            if (!f.isFile) {
                null
            } else {
                try {
                    JSONObject(f.readText())
                } catch (e: Exception) {
                    null
                }
            }
        } ?: return
        activeId = o.optString("active", "")
        val arr = o.optJSONArray("saves") ?: JSONArray()
        for (i in 0 until arr.length()) {
            val s = arr.optJSONObject(i) ?: continue
            val slot = Slot(
                s.optString("id", ""),
                s.optString("name", ""),
                s.optString("created", ""),
                s.optString("last_played", "")
            )
            if (slot.id.isEmpty()) {
                continue
            }
            val named = folderFor(slot.name, slot.id)
            val bare = File(root, slot.id)
            if (!named.exists() && bare.exists()) {
                bare.renameTo(named) // folders used to be just the id
            }
            if (named.exists()) {
                slots.add(slot)
            }
        }
        if (find(activeId) == null) {
            activeId = ""
        }
    }

    /** Town folders copied in by hand ("<name> - <id>" with a save/ folder) that library.json does not list yet */
    private fun adoptFolders() {
        var changed = false
        for (d in root.listFiles().orEmpty()) {
            if (!d.isDirectory || d.name.startsWith("_") || d.name.endsWith(".new") || !File(d, "save").isDirectory) {
                continue
            }
            val cut = d.name.lastIndexOf(" - ")
            val id = if (cut > 0) d.name.substring(cut + 3) else ""
            if (id.isNotEmpty() && find(id) != null) {
                continue
            }
            var name = if (cut > 0) d.name.substring(0, cut) else d.name
            var slotId = id
            if (!ID_PATTERN.matches(slotId) || folderFor(name, slotId) != d) {
                slotId = newId()
                if (!ID_PATTERN.matches(id)) {
                    name = d.name
                }
                if (!d.renameTo(folderFor(name, slotId))) {
                    continue
                }
            }
            slots.add(Slot(slotId, name, now(), ""))
            changed = true
        }
        if (changed) {
            write()
        }
    }

    private fun write() {
        val arr = JSONArray()
        for (s in slots) {
            arr.put(
                JSONObject()
                    .put("id", s.id)
                    .put("name", s.name)
                    .put("created", s.created)
                    .put("last_played", s.lastPlayed)
            )
        }
        val o = JSONObject().put("active", activeId).put("saves", arr)
        // written whole beside it (flushed to the storage), then renamed over it in one step: the old list stays if
        // anything fails (2026-11-26: it was deleted first, so a failed rename lost the list)
        val tmp = File(root, "library.json.new")
        FileOutputStream(tmp).use { out ->
            out.write(o.toString(4).toByteArray(Charsets.UTF_8))
            out.fd.sync()
        }
        val f = File(root, "library.json")
        if (!tmp.renameTo(f)) { // (the old list stays; load() falls back to the new one if the old one is gone)
            Log.error("[ACNL] could not replace $f with ${tmp.name}")
        }
    }

    /**
     * A save on the emulated SD card becomes a town of its own, then goes off the SD card into the backups.
     * (2026-11-26: it used to be copied over the active town's save, with no backup of that town first.)
     */
    private fun importLive() {
        val id = newId()
        val name = "Save from the SD card"
        val dir = folderFor(name, id)
        var ok = copyTree(liveData, File(dir, "save"))
        if (ok && liveMeta.isFile) {
            ok = try {
                liveMeta.copyTo(File(dir, "save.metadata"), overwrite = true)
                true
            } catch (e: Exception) {
                false
            }
        }
        if (ok && liveExt.isDirectory) {
            ok = copyTree(liveExt, File(dir, "extdata"))
        }
        if (!ok) { // (the copy on the SD card stays as it is: tried again next time)
            dir.deleteRecursively()
            return
        }
        slots.add(Slot(id, name, now(), ""))
        if (find(activeId) == null) {
            activeId = id
        }
        write()
        val moved = File(root, "_backups/${stamp("yyyyMMdd-HHmmss")}-from-sd-card")
        moved.mkdirs()
        val gone = liveData.renameTo(File(moved, "save"))
        liveMeta.renameTo(File(moved, "save.metadata"))
        if (liveExt.isDirectory) {
            liveExt.renameTo(File(moved, "extdata"))
        }
        if (!gone) { // (renamed where it is, so it is not taken a second time)
            File(liveData, "garden_plus.dat").renameTo(File(liveData, "garden_plus.dat.imported"))
        }
    }

    /** No town in use (the list was lost, or this is a new library) while there are towns: the one played last */
    private fun pickActive() {
        if (find(activeId) != null || slots.isEmpty()) {
            return
        }
        val best = slots.maxByOrNull { s ->
            val save = File(slotDir(s.id), "save/garden_plus.dat")
            if (save.isFile) save.lastModified() else 0L
        } ?: return
        activeId = best.id
        write()
    }

    /**
     * The town's folder copied into _backups, unless it is the same as its newest backup. Each town keeps its newest
     * KEEP_PER_TOWN and its newest of each of the last KEEP_DAYS days; other towns' backups are not touched.
     * (2026-11-26: 10 for all towns together, so ten starts of a damaged save pushed out every good copy.)
     */
    private fun backupSlot(id: String) {
        val from = slotDir(id)
        if (!from.isDirectory || from.list().isNullOrEmpty()) {
            return
        }
        val backups = File(root, "_backups")
        backups.mkdirs()
        var mine = townBackups(backups, id)
        if (mine.isNotEmpty() && sameTree(from, mine.last())) {
            return
        }
        val name = "${stamp("yyyyMMdd-HHmmss-SSS")} ${from.name}"
        val partial = File(backups, "$name.partial")
        partial.deleteRecursively()
        if (!copyTree(from, partial) || !partial.renameTo(File(backups, name))) {
            partial.deleteRecursively()
            return // (and nothing older is deleted)
        }
        mine = townBackups(backups, id)
        val keep = mine.takeLast(KEEP_PER_TOWN).toMutableSet()
        val days = mutableSetOf<String>()
        for (b in mine.asReversed()) {
            if (days.size >= KEEP_DAYS) {
                break
            }
            if (days.add(b.name.take(8))) {
                keep.add(b)
            }
        }
        for (old in mine) {
            if (old !in keep) {
                old.deleteRecursively()
            }
        }
    }

    private fun townBackups(backups: File, id: String): List<File> =
        backups.listFiles()?.filter {
            it.isDirectory && it.name.endsWith(" - $id") && it.name.contains(' ') && !it.name.endsWith(".partial")
        }?.sortedBy { it.name } ?: emptyList()

    companion object {
        private const val ZEROS = "00000000000000000000000000000000" // Azahar's system and SD card ids
        private const val KEEP_PER_TOWN = 10
        private const val KEEP_DAYS = 7

        /** Both folders hold the same files with the same bytes */
        fun sameTree(a: File, b: File): Boolean {
            val ea = a.listFiles()?.sortedBy { it.name } ?: return false
            val eb = b.listFiles()?.sortedBy { it.name } ?: return false
            if (ea.size != eb.size) {
                return false
            }
            for (i in ea.indices) {
                val x = ea[i]
                val y = eb[i]
                if (x.name != y.name || x.isDirectory != y.isDirectory) {
                    return false
                }
                if (x.isDirectory) {
                    if (!sameTree(x, y)) {
                        return false
                    }
                } else if (x.length() != y.length() || !sameBytes(x, y)) {
                    return false
                }
            }
            return true
        }

        private fun sameBytes(a: File, b: File): Boolean = try {
            a.inputStream().buffered().use { ia ->
                b.inputStream().buffered().use { ib -> sameStreams(ia, ib) }
            }
        } catch (e: Exception) {
            false
        }

        private fun sameStreams(ia: InputStream, ib: InputStream): Boolean {
            val ba = ByteArray(1 shl 16)
            val bb = ByteArray(1 shl 16)
            var na: Int
            do {
                na = ia.fill(ba)
                val nb = ib.fill(bb)
                if (na != nb || !ba.contentEquals(bb)) {
                    return false
                }
            } while (na == ba.size)
            return true
        }

        /** Fills buf as far as the stream allows; the count read (less than buf.size only at the end) */
        private fun InputStream.fill(buf: ByteArray): Int {
            var n = 0
            while (n < buf.size) {
                val r = read(buf, n, buf.size - n)
                if (r < 0) {
                    break
                }
                n += r
            }
            if (n < buf.size) {
                buf.fill(0, n)
            }
            return n
        }
        private val ID_PATTERN = Regex("""\d{8}-\d{6}(-\d+)?""")

        /** What a fresh save folder's .metadata holds (the archive's format info) when a town has none */
        private val DEFAULT_METADATA = byteArrayOf(0, 0, 4, 0, 1, 0, 0, 0, 16, 0, 0, 0, 1, 0, 0, 0)

        fun stamp(pattern: String): String = LocalDateTime.now().format(DateTimeFormatter.ofPattern(pattern))
        fun now(): String = stamp("yyyy-MM-dd'T'HH:mm:ss")

        fun safeName(name: String): String {
            val s = name.map { if ("<>:\"/\\|?*".indexOf(it) >= 0) '_' else it }.joinToString("").trim()
            return s.ifEmpty { "save" }
        }

        fun copyTree(src: File, dst: File): Boolean = try {
            src.isDirectory && src.copyRecursively(dst, overwrite = true)
        } catch (e: Exception) {
            false
        }

        /** dst becomes a copy of src: built next to it first, so a failed copy leaves dst as it was */
        fun replaceTree(src: File, dst: File): Boolean {
            val tmp = File(dst.path + ".new")
            tmp.deleteRecursively()
            if (!copyTree(src, tmp)) {
                tmp.deleteRecursively()
                return false
            }
            dst.deleteRecursively()
            return tmp.renameTo(dst)
        }

        /**
         * The best folder holding a save at or below path: the current game's file name over the old one, the game's
         * own save folder (title/00040000/00198e00/data/00000001) over copies next to it, then the shortest path.
         */
        fun findSaveFolder(path: File): File? {
            val start = if (path.isDirectory) path else path.parentFile ?: return null
            var best: File? = null
            var bestScore = -1
            var seen = 0
            fun consider(dir: File) {
                val plus = File(dir, "garden_plus.dat").isFile
                if (!plus && !File(dir, "garden.dat").isFile) {
                    return
                }
                val score = (if (plus) 4 else 0) +
                    (if (dir.path.contains("00198e00", ignoreCase = true)) 2 else 0) +
                    (if (dir.name == "00000001") 1 else 0)
                if (score > bestScore || (score == bestScore && dir.path.length < (best?.path?.length ?: 0))) {
                    best = dir
                    bestScore = score
                }
            }
            fun walk(dir: File, depth: Int) {
                if (depth > 10 || seen > 50000) {
                    return
                }
                consider(dir)
                for (sub in dir.listFiles().orEmpty()) {
                    if (sub.isDirectory) {
                        seen++
                        walk(sub, depth + 1)
                    }
                }
            }
            walk(start, 0)
            return best
        }
    }
}
