package com.nbtfoundry.termbridge

import android.app.Activity
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.Bundle

class UsbBridgeActivity : Activity() {
    private val usbManager by lazy { getSystemService(USB_SERVICE) as UsbManager }

    private val permissionReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (intent.action != ACTION_USB_PERMISSION) return
            val accessory = accessoryFrom(intent) ?: return
            if (intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)) {
                startBridge(accessory)
            }
            finish()
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(
                permissionReceiver,
                IntentFilter(ACTION_USB_PERMISSION),
                Context.RECEIVER_NOT_EXPORTED
            )
        } else {
            @Suppress("DEPRECATION")
            registerReceiver(permissionReceiver, IntentFilter(ACTION_USB_PERMISSION))
        }

        val attached = accessoryFrom(intent)
        val accessory = attached ?: usbManager.accessoryList?.firstOrNull()
        if (accessory == null) {
            finish()
            return
        }
        if (usbManager.hasPermission(accessory)) {
            startBridge(accessory)
            finish()
        } else {
            val permissionIntent = PendingIntent.getBroadcast(
                this,
                0,
                Intent(ACTION_USB_PERMISSION).setPackage(packageName),
                PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
            )
            usbManager.requestPermission(accessory, permissionIntent)
        }
    }

    override fun onDestroy() {
        try {
            unregisterReceiver(permissionReceiver)
        } catch (_: IllegalArgumentException) {
            // The receiver may not have been registered if creation failed.
        }
        super.onDestroy()
    }

    private fun startBridge(accessory: UsbAccessory) {
        val serviceIntent = Intent(this, UsbBridgeService::class.java)
            .putExtra(UsbManager.EXTRA_ACCESSORY, accessory)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            startForegroundService(serviceIntent)
        } else {
            startService(serviceIntent)
        }
    }

    @Suppress("DEPRECATION")
    private fun accessoryFrom(source: Intent?): UsbAccessory? {
        if (source == null) return null
        return if (Build.VERSION.SDK_INT >= 33) {
            source.getParcelableExtra(UsbManager.EXTRA_ACCESSORY, UsbAccessory::class.java)
        } else {
            source.getParcelableExtra(UsbManager.EXTRA_ACCESSORY)
        }
    }

    companion object {
        const val ACTION_USB_PERMISSION = "com.nbtfoundry.termbridge.USB_PERMISSION"
    }
}
