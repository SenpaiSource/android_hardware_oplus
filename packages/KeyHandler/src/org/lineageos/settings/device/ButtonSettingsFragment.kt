/*
 * SPDX-FileCopyrightText: 2021-2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.device

import android.os.Bundle
import androidx.preference.ListPreference
import androidx.preference.PreferenceManager
import com.android.settingslib.widget.SettingsBasePreferenceFragment

class ButtonSettingsFragment : SettingsBasePreferenceFragment() {

    override fun onCreatePreferences(savedInstanceState: Bundle?, rootKey: String?) {
        setPreferencesFromResource(R.xml.button_panel, rootKey)
        val sp = PreferenceManager.getDefaultSharedPreferences(requireContext())
        val styleRaw = sp.getString(KEY_DIALOG_STYLE, KeyHandler.STYLE_SIDE) ?: KeyHandler.STYLE_SIDE
        if (styleRaw == KeyHandler.STYLE_DYNAMIC_BAR) {
            sp.edit().putString(KEY_DIALOG_STYLE, KeyHandler.STYLE_ALAI_CAPSULE).apply()
            findPreference<ListPreference>(KEY_DIALOG_STYLE)?.value = KeyHandler.STYLE_ALAI_CAPSULE
        }
    }

    companion object {
        private const val KEY_DIALOG_STYLE = "config_dialog_style"
    }
}
