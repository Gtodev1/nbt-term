package com.nbtfoundry.termbridge

import android.app.PendingIntent
import android.content.Intent
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.Bundle
import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.IntentFilter
import android.hardware.usb.UsbAccessory

class UsbBridgeActivity : Activity() {
    private val permissionReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (intent.action != ACTION_USB_PERMISSION) return
            val accessory = intent.getParcelableExtra<UsbAccessory>(UsbManager.EXTRA_ACCESSORY)
            val granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)
            if (granted && accessory != null) {
                startForegroundService(Intent(context, UsbBridgeService::class.java))
                finish()
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        val usbManager = getSystemService(UsbManager::class.java)
        val accessory = intent.getParcelableExtra<UsbAccessory>(UsbManager.EXTRA_ACCESSORY)
            ?: usbManager.accessoryList?.firstOrNull()

        if (accessory == null) {
            finish()
            return
        }

        if (!usbManager.hasPermission(accessory)) {
            val flags = PendingIntent.FLAG_IMMUTABLE
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    registerReceiver(
                        permissionReceiver,
                        IntentFilter(ACTION_USB_PERMISSION),
                        Context.RECEIVER_NOT_EXPORTED
                    )
                } else {
                    registerReceiver(permissionReceiver, IntentFilter(ACTION_USB_PERMISSION))
                }
                val permissionIntent = PendingIntent.getBroadcast(
                    this,
                    0,
                    Intent(ACTION_USB_PERMISSION),
                    flags
                )
                usbManager.requestPermission(accessory, permissionIntent)
            } else {
                finish()
            }
            return
        }

        startForegroundService(Intent(this, UsbBridgeService::class.java))
        finish()
    }

    companion object {
        const val ACTION_USB_PERMISSION = "com.nbtfoundry.termbridge.USB_PERMISSION"
    }

    override fun onDestroy() {
        try {
            unregisterReceiver(permissionReceiver)
        } catch (_: IllegalArgumentException) {
        }
        super.onDestroy()
    }
}
