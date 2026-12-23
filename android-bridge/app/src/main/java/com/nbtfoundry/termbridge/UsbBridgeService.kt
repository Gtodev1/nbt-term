package com.nbtfoundry.termbridge

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Intent
import android.hardware.usb.UsbManager
import android.os.IBinder
import android.os.ParcelFileDescriptor
import java.io.FileInputStream
import java.io.FileOutputStream
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

class UsbBridgeService : Service() {
    private val running = AtomicBoolean(true)
    private var serverSocket: ServerSocket? = null
    private var clientSocket: Socket? = null
    private var accessoryDescriptor: ParcelFileDescriptor? = null
    private val workers = mutableListOf<Thread>()

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        startForegroundNotification()
        thread(name = "usb-bridge-main", isDaemon = false) {
            bridge()
        }
        return START_REDELIVER_INTENT
    }

    private fun startForegroundNotification() {
        val channelId = "nbt_term_bridge"
        val notificationManager = getSystemService(NotificationManager::class.java)
        val channel = NotificationChannel(
            channelId,
            "NBT Term USB Bridge",
            NotificationManager.IMPORTANCE_LOW
        )
        notificationManager.createNotificationChannel(channel)
        val notification = Notification.Builder(this, channelId)
            .setSmallIcon(android.R.drawable.stat_sys_data_usb)
            .setContentTitle("NBT Term bridge")
            .setContentText("Waiting for local terminal connection")
            .setOngoing(true)
            .build()
        startForeground(NOTIFICATION_ID, notification)
    }

    private fun bridge() {
        val usbManager = getSystemService(UsbManager::class.java)
        val accessory = usbManager.accessoryList?.firstOrNull()
        if (accessory == null) {
            stopSelf()
            return
        }
        if (!usbManager.hasPermission(accessory)) {
            stopSelf()
            return
        }

        accessoryDescriptor = usbManager.openAccessory(accessory)
        if (accessoryDescriptor == null) {
            stopSelf()
            return
        }

        val server = ServerSocket()
        server.reuseAddress = true
        server.bind(java.net.InetSocketAddress(InetAddress.getByName("127.0.0.1"), 19119), 1)
        serverSocket = server

        val client = try {
            server.accept()
        } catch (_: Exception) {
            closeAll()
            stopSelf()
            return
        }
        client.tcpNoDelay = true
        clientSocket = client

        val descriptor = accessoryDescriptor!!
        val usbIn = FileInputStream(descriptor.fileDescriptor)
        val usbOut = FileOutputStream(descriptor.fileDescriptor)
        val sockIn = client.getInputStream()
        val sockOut = client.getOutputStream()

        val usbToSocket = thread(name = "usb-in-sock-out", isDaemon = true) {
            val buffer = ByteArray(16 * 1024)
            try {
                while (running.get()) {
                    val count = usbIn.read(buffer)
                    if (count < 0) break
                    if (count > 0) sockOut.write(buffer, 0, count)
                    sockOut.flush()
                }
            } catch (_: Exception) {
            } finally {
                running.set(false)
                closeAll()
            }
        }

        val socketToUsb = thread(name = "sock-in-usb-out", isDaemon = true) {
            val buffer = ByteArray(16 * 1024)
            try {
                while (running.get()) {
                    val count = sockIn.read(buffer)
                    if (count < 0) break
                    if (count > 0) usbOut.write(buffer, 0, count)
                    usbOut.flush()
                }
            } catch (_: Exception) {
            } finally {
                running.set(false)
                closeAll()
            }
        }

        synchronized(workers) {
            workers.add(usbToSocket)
            workers.add(socketToUsb)
        }
    }

    override fun onDestroy() {
        running.set(false)
        closeAll()
        synchronized(workers) {
            for (worker in workers) {
                if (worker !== Thread.currentThread()) {
                    worker.join(1000)
                }
            }
            workers.clear()
        }
        super.onDestroy()
    }

    private fun closeAll() {
        try {
            clientSocket?.close()
        } catch (_: Exception) {
        }
        try {
            serverSocket?.close()
        } catch (_: Exception) {
        }
        try {
            accessoryDescriptor?.close()
        } catch (_: Exception) {
        }
        clientSocket = null
        serverSocket = null
        accessoryDescriptor = null
    }

    companion object {
        private const val NOTIFICATION_ID = 19119
    }
}
