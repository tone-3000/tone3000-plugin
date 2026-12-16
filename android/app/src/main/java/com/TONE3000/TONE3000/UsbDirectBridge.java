package com.TONE3000.TONE3000;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbInterface;
import android.hardware.usb.UsbManager;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.os.Build;

import java.lang.ref.WeakReference;

/**
 * The Java half of the "USB Direct" audio device: finding the audio
 * interface, asking for access to it, and holding the connection whose file
 * descriptor the native driver works on. Everything the device is told goes
 * through that descriptor from native code (plugin/src/UsbDirectAudioDevice.cpp),
 * which calls the static methods here on the message thread.
 */
public final class UsbDirectBridge {
    private static final String ACTION_PERMISSION = "com.TONE3000.TONE3000.USB_PERMISSION";
    private static final int SUBCLASS_AUDIO_STREAMING = 2;

    private static UsbManager usbManager;
    private static UsbDeviceConnection connection;
    private static UsbDevice device;
    private static WeakReference<Activity> activityRef;
    private static boolean receiverRegistered;
    /** The device the native side has been told is ready, or -1. */
    private static int announcedDeviceId = -1;
    /** The device the user has been asked about, or -1. */
    private static int askedDeviceId = -1;

    private UsbDirectBridge() {}

    /** Called as the activity is created, before any audio starts. */
    public static void register(Activity activity) {
        activityRef = new WeakReference<>(activity);
        usbManager = (UsbManager) activity.getSystemService(Context.USB_SERVICE);
        restoreKernelDriver();
        if (receiverRegistered) return;
        receiverRegistered = true;
        IntentFilter unplug = new IntentFilter(UsbManager.ACTION_USB_DEVICE_DETACHED);
        Context app = activity.getApplicationContext();
        if (Build.VERSION.SDK_INT >= 33)
            app.registerReceiver(unplugReceiver, unplug, Context.RECEIVER_EXPORTED);
        else
            app.registerReceiver(unplugReceiver, unplug);
    }

    /** Tell the native side the interface is ready (once per attached
        device) or, without access to it, ask for access (once per attached
        device). Called on every resume, which is where both ways of getting
        access end: an interface plugged in comes from Android as a new
        intent to the activity, with access given if the user agreed to open
        the app for it (the manifest's USB_DEVICE_ATTACHED filter); one that
        was attached before the app started is asked about here, and the
        prompt's dismissal is a resume. Only an activity in front can ask:
        the system dismisses a prompt requested from the background. */
    public static void ensurePermission(Activity activity) {
        if (usbManager == null) register(activity);
        UsbDevice d = findAudioDevice();
        if (d == null) return;
        if (usbManager.hasPermission(d)) {
            if (announcedDeviceId != d.getDeviceId()) {
                announcedDeviceId = d.getDeviceId();
                nativeDeviceReady();
            }
            return;
        }
        if (askedDeviceId == d.getDeviceId()) return;
        askedDeviceId = d.getDeviceId();
        Intent reply = new Intent(ACTION_PERMISSION);
        reply.setPackage(activity.getPackageName());
        int flags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= 31) flags |= PendingIntent.FLAG_MUTABLE;
        PendingIntent pi = PendingIntent.getBroadcast(activity, 0, reply, flags);
        usbManager.requestPermission(d, pi);
    }

    public static boolean isAvailable() {
        return findAudioDevice() != null;
    }

    /** Attached, and the user has allowed this app to use it. */
    public static boolean isReady() {
        UsbDevice d = findAudioDevice();
        return d != null && usbManager.hasPermission(d);
    }

    public static String deviceName() {
        UsbDevice d = findAudioDevice();
        String name = d != null ? d.getProductName() : null;
        return name != null && !name.isEmpty() ? name : "USB audio device";
    }

    /** The built-in speaker's audio device id, or 0 if there is none. The
        native side parks its silent realtime-thread streams there, away from
        the USB output it has taken over. */
    public static int builtInSpeakerId() {
        Activity activity = activityRef != null ? activityRef.get() : null;
        if (activity == null) return 0;
        AudioManager audio = (AudioManager) activity.getSystemService(Context.AUDIO_SERVICE);
        if (audio == null) return 0;
        for (AudioDeviceInfo info : audio.getDevices(AudioManager.GET_DEVICES_OUTPUTS)) {
            if (info.getType() == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER) return info.getId();
        }
        return 0;
    }

    /** Open (or reuse) the connection to the interface. Returns its usbfs
        file descriptor, which stays this class's to close, or -1. */
    public static int openDevice() {
        UsbDevice d = findAudioDevice();
        if (d == null || usbManager == null) return -1;
        if (connection != null && device != null && device.getDeviceId() == d.getDeviceId())
            return connection.getFileDescriptor();
        closeDevice();
        if (!usbManager.hasPermission(d)) return -1;
        UsbDeviceConnection conn = usbManager.openDevice(d);
        if (conn == null) return -1;
        connection = conn;
        device = d;
        return conn.getFileDescriptor();
    }

    public static void closeDevice() {
        if (connection != null) {
            connection.close();
            connection = null;
            device = null;
        }
    }

    /** The interface's descriptors. Without an open connection this opens
        one just to read them. */
    public static byte[] getRawDescriptors() {
        if (connection != null) return connection.getRawDescriptors();
        UsbDevice d = findAudioDevice();
        if (d == null || usbManager == null || !usbManager.hasPermission(d)) return null;
        UsbDeviceConnection peek = usbManager.openDevice(d);
        if (peek == null) return null;
        try {
            return peek.getRawDescriptors();
        } finally {
            peek.close();
        }
    }

    /** The first attached device with an audio stream: an audio interface,
        as opposed to a MIDI controller (audio class, no streaming). */
    private static UsbDevice findAudioDevice() {
        if (usbManager == null) return null;
        for (UsbDevice d : usbManager.getDeviceList().values()) {
            for (int i = 0; i < d.getInterfaceCount(); ++i) {
                UsbInterface intf = d.getInterface(i);
                if (intf.getInterfaceClass() == UsbConstants.USB_CLASS_AUDIO
                        && intf.getInterfaceSubclass() == SUBCLASS_AUDIO_STREAMING)
                    return d;
            }
        }
        return null;
    }

    /** An app killed while USB Direct holds the interface leaves it with no
        kernel driver, and Android with an audio device it cannot open. Put
        that right before anything opens audio. */
    private static void restoreKernelDriver() {
        if (connection != null) return;
        UsbDevice d = findAudioDevice();
        if (d == null || !usbManager.hasPermission(d)) return;
        UsbDeviceConnection conn = usbManager.openDevice(d);
        if (conn == null) return;
        try {
            nativeRestoreKernelDriver(conn.getFileDescriptor(), conn.getRawDescriptors());
        } finally {
            conn.close();
        }
    }

    private static final BroadcastReceiver unplugReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            announcedDeviceId = -1;
            askedDeviceId = -1;
            UsbDevice gone = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
            if (device != null && gone != null && gone.getDeviceId() == device.getDeviceId())
                closeDevice();
        }
    };

    /** Binds the kernel's audio driver to any AudioControl interface that
        has no driver (plugin/src/UsbDirectAudioDevice.cpp). */
    private static native void nativeRestoreKernelDriver(int fd, byte[] descriptors);

    /** An interface is attached and this app may use it. */
    private static native void nativeDeviceReady();
}
