// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

/**
 * What a patch file has for a wide picture.
 *
 * A file of the community database is for one game and has many patches: 16:9 next to 21:9, 60 next to 120 frames a
 * second, cheats and fixes. Each is a `[Name]` with `Key = Value` lines and codes. They must not be mixed: only the one
 * for the wide picture is wanted here, and what it says it needs.
 */
internal data class WidescreenPatch(
    val blocks: List<CheatBlock>,
    /** The patch changes the view of the game itself, so the core must not widen it once more. */
    val replacesCoreWidescreen: Boolean
) {
    private class Section(val name: String) {
        val values = mutableListOf<Pair<String, String>>()
        val codes = mutableListOf<String>()

        operator fun get(key: String): String? = values.lastOrNull { it.first.equals(key, ignoreCase = true) }?.second
        fun all(key: String): List<String> = values.filter { it.first.equals(key, ignoreCase = true) }.map { it.second }
        fun isOn(key: String): Boolean = this[key].let { it.equals("true", ignoreCase = true) || it == "1" }
        val aspectRatio: String? get() = this["OverrideAspectRatio"]?.replace(" ", "")
    }

    companion object {
        private const val ASPECT_RATIO = "16:9"
        private val HEADER = Regex("\\[(.+)]")
        private val VALUE = Regex("([A-Za-z]\\w*)\\s*=\\s*(.*)")
        private val CODE = Regex("[0-9A-Fa-f]{8}[\\s:+-]+[0-9A-Fa-f]{1,8}")
        private val PNACH = Regex("d?patch\\s*=.*", RegexOption.IGNORE_CASE)
        private val COMMENT = Regex("(?<!\\\\)[;#]|//")
        private val BIG_MEMORY = Regex("(4|8)MB", RegexOption.IGNORE_CASE)

        /** Null if [text] has nothing for a wide picture, or only what can't be used now. */
        fun read(text: String, bigMemory: Boolean = false, hardcore: Boolean = false): WidescreenPatch? {
            val sections = sections(text)
            val main = sections.firstOrNull { it.aspectRatio == ASPECT_RATIO && it.canRun(bigMemory, hardcore) } ?: return null
            val chosen = linkedSetOf(main)
            // Fixes for things that only a wide picture shows.
            sections.filterTo(chosen) {
                it.isOn("EnableWithWidescreen") && it.aspectRatio == null && it.canRun(bigMemory, hardcore)
            }
            return create(chosen, sections, bigMemory, hardcore)
        }

        /** A fix for the wide picture that the core makes, in a file without a patch of its own for it. */
        fun readFixes(text: String, bigMemory: Boolean = false, hardcore: Boolean = false): WidescreenPatch? {
            val sections = sections(text)
            if (sections.any { it.aspectRatio == ASPECT_RATIO }) return null
            val chosen = sections.filter {
                it.isOn("EnableWithWidescreen") && it.aspectRatio == null && it.canRun(bigMemory, hardcore)
            }
            return if (chosen.isEmpty()) null else create(chosen, sections, bigMemory, hardcore)
        }

        /** Whether a file is worth keeping, whatever the settings are now. */
        fun isIn(text: String): Boolean =
            sections(text).any { it.codes.isNotEmpty() && (it.aspectRatio == ASPECT_RATIO || it.isOn("EnableWithWidescreen")) }

        /** False for a file that doesn't say which of its codes are for a wide picture. */
        fun describesItself(text: String): Boolean =
            sections(text).any { it.aspectRatio != null || it["EnableWithWidescreen"] != null }

        private fun create(
            chosen: Collection<Section>, all: List<Section>, bigMemory: Boolean, hardcore: Boolean
        ): WidescreenPatch? {
            val needed = linkedSetOf<Section>()
            fun add(section: Section): Boolean {
                if (section in needed) return true
                if (!section.canRun(bigMemory, hardcore)) return false
                needed += section
                return section.all("Requires").all { name ->
                    all.firstOrNull { it.name.equals(name, ignoreCase = true) }?.let(::add) == true
                }
            }
            if (!chosen.all(::add)) return null
            return WidescreenPatch(
                blocks = needed.mapIndexed { index, section ->
                    CheatBlock(
                        id = "widescreen_$index",
                        title = section.name,
                        lines = section.codes.toList(),
                        enabled = true,
                        author = section["Author"]?.takeIf(String::isNotBlank),
                        sectioned = true
                    )
                },
                replacesCoreWidescreen = needed.any { it.isOn("DisableWidescreenRendering") }
            )
        }

        private fun Section.canRun(bigMemory: Boolean, hardcore: Boolean): Boolean {
            if (codes.isEmpty() || isOn("Ignore") || isOn("RequiresRestart")) return false
            if (hardcore && isOn("DisallowForAchievements")) return false
            if (this["Type"].let { it != null && !it.equals("Gameshark", ignoreCase = true) }) return false
            // The core has the memory of the console, or 8 MB if the player wants that.
            val memory = this["OverrideRAMSize"]
            return (memory == null || memory.equals("2MB", ignoreCase = true) || (bigMemory && BIG_MEMORY.matches(memory))) &&
                (bigMemory || !isOn("Enable8MBRAM")) && !isOn("Enable16MBRAM") && this["OverrideVRAMSize"] == null
        }

        private fun sections(text: String): List<Section> {
            val sections = mutableListOf<Section>()
            text.lineSequence().forEach { raw ->
                val line = raw.trim().trimStart('\uFEFF')
                HEADER.matchEntire(line.split(COMMENT, 2).first().trim())?.let {
                    sections += Section(it.groupValues[1].trim())
                    return@forEach
                }
                val section = sections.lastOrNull() ?: return@forEach
                val body = line.split(COMMENT, 2).first().trim()
                when {
                    CODE.matches(body) || PNACH.matches(body) -> section.codes += body
                    else -> VALUE.matchEntire(body)?.let { section.values += it.groupValues[1] to it.groupValues[2].trim() }
                }
            }
            return sections
        }
    }
}
