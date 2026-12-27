package com.indibeningi.questlibrarysync;

import android.app.*;
import android.content.*;
import android.os.*;
import android.util.Log;

/** Bounded CPU lease. No network/storage access and no boot receiver. */
public final class WakeService extends Service {
    private static final long LEASE_MS = 120000;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private PowerManager.WakeLock wake;
    static volatile boolean held = false;
    static volatile long expires = 0;
    private final Runnable expire = new Runnable() { @Override public void run() { stopSelf(); } };

    @Override public void onCreate() {
        super.onCreate();
        NotificationManager manager = getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel("sync", "Beat Saber update", NotificationManager.IMPORTANCE_LOW));
        Intent stop = new Intent(this, WakeService.class).setAction("STOP");
        PendingIntent pending = PendingIntent.getService(this, 1, stop, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        Notification notification = new Notification.Builder(this, "sync")
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle("Library Sync actualizando")
            .setContentText("CPU kept awake while Beat Saber updates. Released when done.")
            .setOngoing(true).addAction(new Notification.Action.Builder(null, "Stop protection", pending).build()).build();
        startForeground(1042, notification);
        wake = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "QuestLibrarySync:Update");
        wake.setReferenceCounted(false);
        handler.postDelayed(expire, LEASE_MS);
    }
    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null || !"LEASE".equals(intent.getAction())) { stopSelf(); return START_NOT_STICKY; }
        wake.acquire(LEASE_MS);
        held = wake.isHeld(); expires = SystemClock.elapsedRealtime() + LEASE_MS;
        handler.removeCallbacks(expire); handler.postDelayed(expire, LEASE_MS);
        Log.i("QuestLibrarySyncHelper", "CPU lease acquired/renewed for 120 seconds");
        return START_NOT_STICKY;
    }
    @Override public void onDestroy() {
        handler.removeCallbacks(expire);
        if (wake != null && wake.isHeld()) wake.release();
        held = false; expires = 0;
        stopForeground(STOP_FOREGROUND_REMOVE);
        Log.i("QuestLibrarySyncHelper", "CPU lease released");
        super.onDestroy();
    }
    @Override public IBinder onBind(Intent intent) { return null; }
}
