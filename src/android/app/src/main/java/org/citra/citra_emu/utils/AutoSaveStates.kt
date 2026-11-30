// Copyright © 2026 Danele Murua
// SPDX-License-Identifier: MIT

package org.citra.citra_emu.utils

import androidx.preference.PreferenceManager
import org.citra.citra_emu.CitraApplication
import org.citra.citra_emu.NativeLibrary

object AutoSaveStates {
    const val PREF_INTERVAL = "AutoSaveStateInterval"
    const val PREF_ON_LEAVE = "AutoSaveStateOnLeave"
    const val PREF_RESUME = "AutoSaveStateResume"
    const val PREF_KEPT = "AutoSaveStatesKept"
    const val DEFAULT_INTERVAL = 5
    const val DEFAULT_KEPT = 5
    const val MAX_INTERVAL = 30

    private const val FIRST = NativeLibrary.AUTO_SAVESTATE_FIRST_SLOT
    private const val SLOTS = NativeLibrary.AUTO_SAVESTATE_SLOTS

    private val preferences
        get() = PreferenceManager.getDefaultSharedPreferences(CitraApplication.appContext)

    val intervalMinutes: Int
        get() = preferences.getInt(PREF_INTERVAL, DEFAULT_INTERVAL)

    val saveOnLeave: Boolean
        get() = preferences.getBoolean(PREF_ON_LEAVE, true)

    val resumeOnLaunch: Boolean
        get() = preferences.getBoolean(PREF_RESUME, true)

    val kept: Int
        get() = preferences.getInt(PREF_KEPT, DEFAULT_KEPT).coerceIn(1, SLOTS)

    fun isAutomatic(slot: Int): Boolean = slot >= FIRST && slot < FIRST + SLOTS

    /// The automatic states in the kept slots, newest first
    fun list(states: Array<NativeLibrary.SaveStateInfo>?): List<NativeLibrary.SaveStateInfo> {
        val last = FIRST + kept
        return states.orEmpty()
            .filter { it.slot >= FIRST && it.slot < last && it.time != null }
            .sortedByDescending { it.time }
    }

    /// Asks for a save to the empty or oldest kept slot, false when the emulation cannot take it
    fun save(): Boolean {
        val states = NativeLibrary.getSavestateInfo() ?: return false
        val automatic = states.filter { isAutomatic(it.slot) }
        val last = FIRST + kept
        automatic.filter { it.slot >= last }.forEach { NativeLibrary.deleteState(it.slot) }
        val current = automatic.filter { it.slot < last }
        val slot = (FIRST until last).firstOrNull { slot -> current.none { it.slot == slot } }
            ?: current.minByOrNull { it.time?.time ?: 0L }?.slot
            ?: FIRST
        return NativeLibrary.saveStateNow(slot)
    }
}
