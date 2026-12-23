package com.nbtfoundry.termbridge

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.IBinder
import android.os.ParcelFileDescriptor
import java.io.FileInputStream
import java.io.FileOutputStream
import java.net.ServerSocket
import java.net.Socket
import java.net.InetAddress
import java.util.concurrent.atomic.AtomicBoolean

class UsbBridgeService : Service() {
    private val stopping = AtomicBoolean(false)
    @Volatile private var server: ServerSocket? = null
    @Volatile private var client: Socket? = null
    @Volatile private var accessoryFd: ParcelFileDescriptor? = null
    private var bridgeThread: Thread? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        startForeground(NOTIFICATION_ID, buildNotification())
        if (bridgeThread == null) {
            val accessory = accessoryFrom(intent)
            if (accessory == null) {
                stopSelf(startId)
                return START_NOT_STICKY
            }
            bridgeThread = Thread({ runBridge(accessory) }, "usb-accessory-bridge").also {
                it.start()
            }
        }
        return START_NOT_STICKY
    }

    private fun runBridge(accessory: android.hardware.usb.UsbAccessory) {
        try {
            val manager = getSystemService(Context.USB_SERVICE) as UsbManager
            val descriptor = manager.openAccessory(accessory)
                ?: throw IllegalStateException("UsbManager.openAccessory returned null")
            accessoryFd = descriptor
            val socketServer = ServerSocket().apply {
                reuseAddress = true
                bind(java.net.InetSocketAddress(InetAddress.getByName("127.0.0.1"), PORT), 1)
            }
            server = socketServer
            val accepted = socketServer.accept()
            accepted.tcpNoDelay = true
            client = accepted

            val usbIn = FileInputStream(descriptor.fileDescriptor)
            val usbOut = FileOutputStream(descriptor.fileDescriptor)
            val sockIn = accepted.getInputStream()
            val sockOut = accepted.getOutputStream()
            val usbToSocket = Thread(
                { copyStream(usbIn, sockOut) },
                "usb-to-socket"
            )
            val socketToUsb = Thread(
                { copyStream(sockIn, usbOut) },
                "socket-to-usb"
            )
            usbToSocket.start()
            socketToUsb.start()
            usbToSocket.join()
            closeClientSide()
            socketToUsb.join()
        } catch (exception: Exception) {
            if (!stopping.get()) {
                android.util.Log.e(TAG, "USB bridge stopped", exception)
            }
        } finally {
            closeClientSide()
            stopSelf()
        }
    }

    private fun copyStream(input: java.io.InputStream, output: java.io.OutputStream) {
        val buffer = ByteArray(16 * 1024)
        try {
            while (!stopping.get()) {
                val count = input.read(buffer)
                if (count < 0) break
                output.write(buffer, 0, count)
                output.flush()
            }
        } catch (exception: Exception) {
            if (!stopping.get()) {
                android.util.Log.d(TAG, "Bridge stream closed", exception)
            }
        } finally {
            closeClientSide()
        }
    }

    @Suppress("DEPRECATION")
    private fun accessoryFrom(intent: Intent?): android.hardware.usb.UsbAccessory? {
        if (intent == null) return null
        return if (Build.VERSION.SDK_INT >= 33) {
            intent.getParcelableExtra(UsbManager.EXTRA_ACCESSORY,
                android.hardware.usb.UsbAccessory::class.java)
        } else {
            intent.getParcelableExtra(UsbManager.EXTRA_ACCESSORY)
        }
    }

    private fun buildNotification(): Notification {
        val manager = getSystemService(NotificationManager::class.java)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            manager.createNotificationChannel(
                NotificationChannel(CHANNEL_ID, "NBT terminal bridge",
                    NotificationManager.IMPORTANCE_LOW)
            )
        }
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(this, CHANNEL_ID)
                .setContentTitle("NBT terminal bridge")
                .setContentText("USB accessory terminal is ready")
                .setSmallIcon(android.R.drawable.stat_sys_data_usb)
                .setOngoing(true)
                .build()
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
                .setContentTitle("NBT terminal bridge")
                .setContentText("USB accessory terminal is ready")
                .setSmallIcon(android.R.drawable.stat_sys_data_usb)
                .setOngoing(true)
                .build()
        }
    }

    private fun closeClientSide() {
        try {
            client?.close()
        } catch (_: Exception) {
        }
        try {
            server?.close()
        } catch (_: Exception) {
        }
        try {
            accessoryFd?.close()
        } catch (_: Exception) {
        }
    }

    override fun onDestroy() {
        stopping.set(true)
        closeClientSide()
        bridgeThread?.interrupt()
        super.onDestroy()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    companion object {
        private const val TAG = "UsbBridgeService"
        private const val CHANNEL_ID = "nbt_term_bridge"
        private const val NOTIFICATION_ID = 19119
        private const val PORT = 19119
    }
}
