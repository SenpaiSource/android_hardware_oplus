/*
 * Copyright (C) 2021-2025 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.settings.device

import android.app.NotificationManager
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.media.AudioManager
import android.media.AudioSystem
import android.os.SystemClock
import android.os.VibrationAttributes
import android.os.VibrationEffect
import android.os.Vibrator
import android.provider.Settings
import android.util.Log
import android.view.KeyEvent
import com.android.internal.os.DeviceKeyHandler
import java.io.File
import java.util.concurrent.Executors

class KeyHandler(private val context: Context) : DeviceKeyHandler {
    private val audioManager = context.getSystemService(AudioManager::class.java)!!
    private val cameraManager = context.getSystemService(CameraManager::class.java)!!
    private val notificationManager = context.getSystemService(NotificationManager::class.java)!!
    private val vibrator = context.getSystemService(Vibrator::class.java)!!

    private val packageContext =
        context.createPackageContext(KeyHandler::class.java.getPackage()!!.name, 0)
    private val sharedPreferences
        get() =
            packageContext.getSharedPreferences(
                packageContext.packageName + "_preferences",
                Context.MODE_PRIVATE or Context.MODE_MULTI_PROCESS,
            )

    private val executorService = Executors.newSingleThreadExecutor()

    private var wasMuted = false
    private var currentPosition = -1
    private val broadcastReceiver =
        object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                when (intent.action) {
                    AudioManager.STREAM_MUTE_CHANGED_ACTION -> {
                        val stream = intent.getIntExtra(AudioManager.EXTRA_VOLUME_STREAM_TYPE, -1)
                        val state =
                            intent.getBooleanExtra(AudioManager.EXTRA_STREAM_VOLUME_MUTED, false)
                        if (stream == AudioSystem.STREAM_MUSIC && !state) {
                            wasMuted = false
                        }
                    }

                    Intent.ACTION_BOOT_COMPLETED -> {
                        populateKeyState(true)
                        WifiLatencyManager.onBootCompleted(context)
                    }
                }
            }
        }

    init {
        populateKeyState(true)
        context.registerReceiver(
            broadcastReceiver,
            IntentFilter().apply {
                addAction(AudioManager.STREAM_MUTE_CHANGED_ACTION)
                addAction(Intent.ACTION_BOOT_COMPLETED)
            },
        )
        WifiLatencyManager.init(context)
    }

    override fun handleKeyEvent(event: KeyEvent): KeyEvent? {
        val device = event.device ?: return event
        if (device.isExternal || event.keyCode != KeyEvent.KEYCODE_F3) {
            return event
        }

        if (event.action == KeyEvent.ACTION_DOWN) {
            populateKeyState(false)
        }

        return null
    }

    private fun populateKeyState(firstRun: Boolean) {
        try {
            val file = File("/proc/tristatekey/tri_state")
            if (file.exists()) {
                val newPosition = when (file.readText().trim()) {
                    "1" -> POSITION_TOP
                    "2" -> POSITION_MIDDLE
                    "3" -> POSITION_BOTTOM
                    else -> return
                }
                if (!firstRun && newPosition == currentPosition) {
                    return
                }
                currentPosition = newPosition
                handleMode(newPosition, firstRun)
            }
        } catch (e: Throwable) {
            Log.e(TAG, "Failed to read tri_state", e)
        }
    }

    private fun vibrateIfNeeded(mode: Int) {
        when (mode) {
            AudioManager.RINGER_MODE_VIBRATE ->
                vibrator.vibrate(MODE_VIBRATION_EFFECT, HARDWARE_FEEDBACK_VIBRATION_ATTRIBUTES)
            AudioManager.RINGER_MODE_NORMAL ->
                vibrator.vibrate(MODE_NORMAL_EFFECT, HARDWARE_FEEDBACK_VIBRATION_ATTRIBUTES)
        }
    }

    private fun handleMode(position: Int, firstRun: Boolean) {
        val muteMedia = sharedPreferences.getBoolean(MUTE_MEDIA_WITH_SILENT, false)
        val showDialog = sharedPreferences.getBoolean(SHOW_DIALOG, true)
        val dialogStyle = sharedPreferences.getString(DIALOG_STYLE, STYLE_SIDE) ?: STYLE_SIDE

        val mode =
            when (position) {
                POSITION_TOP -> sharedPreferences.getString(ALERT_SLIDER_TOP_KEY, "0")!!.toInt()
                POSITION_MIDDLE ->
                    sharedPreferences.getString(ALERT_SLIDER_MIDDLE_KEY, "1")!!.toInt()
                POSITION_BOTTOM ->
                    sharedPreferences.getString(ALERT_SLIDER_BOTTOM_KEY, "2")!!.toInt()
                else -> return
            }

        executorService.submit {
            when (mode) {
                AudioManager.RINGER_MODE_SILENT -> {
                    setZenMode(Settings.Global.ZEN_MODE_OFF)
                    audioManager.ringerModeInternal = mode
                    if (muteMedia) {
                        audioManager.adjustVolume(AudioManager.ADJUST_MUTE, 0)
                        wasMuted = true
                    }
                }
                AudioManager.RINGER_MODE_VIBRATE,
                AudioManager.RINGER_MODE_NORMAL -> {
                    setZenMode(Settings.Global.ZEN_MODE_OFF)
                    audioManager.ringerModeInternal = mode
                    if (muteMedia && wasMuted) {
                        audioManager.adjustVolume(AudioManager.ADJUST_UNMUTE, 0)
                    }
                }
                ZEN_PRIORITY_ONLY,
                ZEN_TOTAL_SILENCE,
                ZEN_ALARMS_ONLY -> {
                    audioManager.ringerModeInternal = AudioManager.RINGER_MODE_NORMAL
                    setZenMode(mode - ZEN_OFFSET)
                    if (muteMedia && wasMuted) {
                        audioManager.adjustVolume(AudioManager.ADJUST_UNMUTE, 0)
                    }
                }
                TORCH_ON,
                TORCH_OFF -> {
                    val cameraId =
                        cameraManager.cameraIdList.firstOrNull { id ->
                            cameraManager
                                .getCameraCharacteristics(id)
                                .get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true
                        }
                    if (cameraId != null) {
                        cameraManager.setTorchMode(cameraId, mode == TORCH_ON)
                    }
                }
            }

            if (!firstRun) {
                if (showDialog) sendNotification(position, mode, dialogStyle)
                vibrateIfNeeded(mode)
            }
        }
    }

    private fun setZenMode(zenMode: Int) {
        // Set zen mode
        notificationManager.setZenMode(zenMode, null, TAG)

        // Wait until zen mode change is committed (bounded so the executor cannot stall).
        val deadline = SystemClock.elapsedRealtime() + ZEN_MODE_TIMEOUT_MS
        while (notificationManager.zenMode != zenMode && SystemClock.elapsedRealtime() < deadline) {
            Thread.sleep(10)
        }
    }

    private fun sendNotification(position: Int, mode: Int, style: String) {
        context.sendBroadcast(
            Intent(CHANGED_ACTION).apply {
                putExtra("position", position)
                putExtra("mode", mode)
                putExtra("style", style)
            }
        )
    }

    companion object {
        private const val TAG = "KeyHandler"
        private const val ZEN_MODE_TIMEOUT_MS = 1000L

        // Intent actions
        const val CHANGED_ACTION = "org.lineageos.settings.UPDATE_SETTINGS"

        // Slider key positions
        const val POSITION_TOP = 1
        const val POSITION_MIDDLE = 2
        const val POSITION_BOTTOM = 3

        // Preference keys
        private const val ALERT_SLIDER_TOP_KEY = "config_top_position"
        private const val ALERT_SLIDER_MIDDLE_KEY = "config_middle_position"
        private const val ALERT_SLIDER_BOTTOM_KEY = "config_bottom_position"
        private const val MUTE_MEDIA_WITH_SILENT = "config_mute_media"
        private const val SHOW_DIALOG = "config_show_dialog"
        private const val DIALOG_STYLE = "config_dialog_style"

        // Dialog styles
        const val STYLE_SIDE = "side"
        const val STYLE_ALAI_CAPSULE = "alai_capsule"
        const val STYLE_DYNAMIC_BAR = "dynamic_bar"

        // ZEN constants
        private const val ZEN_OFFSET = 2
        const val ZEN_PRIORITY_ONLY = 3
        const val ZEN_TOTAL_SILENCE = 4
        const val ZEN_ALARMS_ONLY = 5

        // Torch constants
        private const val TORCH_OFFSET = 8
        const val TORCH_ON = TORCH_OFFSET + 0
        const val TORCH_OFF = TORCH_OFFSET + 1

        // Vibration attributes
        private val HARDWARE_FEEDBACK_VIBRATION_ATTRIBUTES =
            VibrationAttributes.createForUsage(VibrationAttributes.USAGE_HARDWARE_FEEDBACK)

        // Vibration effects
        private val MODE_NORMAL_EFFECT = VibrationEffect.get(VibrationEffect.EFFECT_HEAVY_CLICK)
        private val MODE_VIBRATION_EFFECT = VibrationEffect.get(VibrationEffect.EFFECT_DOUBLE_CLICK)
    }
}
