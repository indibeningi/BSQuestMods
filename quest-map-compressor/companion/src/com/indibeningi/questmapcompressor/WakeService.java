package com.indibeningi.questmapcompressor;

import android.app.*;
import android.content.*;
import android.os.*;
import android.util.Log;

/** Bounded CPU lease. No network/storage access and no boot receiver. */
public final class WakeService extends Service {
    private static final long LEASE_MS = 120000;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private PowerManager.WakeLock wake;
    private boolean registered=false;
    private final BroadcastReceiver charger=new BroadcastReceiver(){
        @Override public void onReceive(Context context,Intent intent){if(!safeToWork())stopSelf();}
    };
    private boolean safeToWork(){
        Intent battery=registerReceiver(null,new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        return battery!=null && battery.getIntExtra("plugged",0)!=0 && battery.getIntExtra("temperature",0)<450 &&
            (Build.VERSION.SDK_INT<29 || getSystemService(PowerManager.class).getCurrentThermalStatus()<PowerManager.THERMAL_STATUS_SEVERE);
    }
    static volatile String token="";
    static volatile boolean held = false;
    static volatile long expires = 0;
    private static volatile WakeService running;
    /**
     * Extends the lease of a running service. It is asked through StatusProvider:
     * Android refuses startForegroundService() once the game is in the background,
     * which is exactly when a sleeping headset needs the renewal.
     */
    static void renew(String request) {
        WakeService service = running;
        if (service != null) service.extend(request);
    }
    private synchronized void extend(String request) {
        if (running != this || !token.equals(request) ||
            request.equals(getSharedPreferences("wake",0).getString("blocked","")) || !safeToWork()) return;
        acquire();
    }
    private synchronized void acquire() {
        wake.acquire(LEASE_MS);
        held = wake.isHeld(); expires = SystemClock.elapsedRealtime() + LEASE_MS;
        handler.removeCallbacks(expire); handler.postDelayed(expire, LEASE_MS);
    }
    private final Runnable expire = new Runnable() { @Override public void run() { stopSelf(); } };

    @Override public void onCreate() {
        super.onCreate();
        NotificationManager manager = getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel("sync", "Beat Saber compression", NotificationManager.IMPORTANCE_LOW));
        Intent stop = new Intent(this, WakeService.class).setAction("STOP");
        PendingIntent pending = PendingIntent.getService(this, 1, stop, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        Notification notification = new Notification.Builder(this, "sync")
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle("Map Compressor comprimiendo")
            .setContentText("CPU kept awake while Beat Saber compresses. Released when done.")
            .setOngoing(true).addAction(new Notification.Action.Builder(null, "Stop protection", pending).build()).build();
        startForeground(1042, notification);
        wake = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "QuestMapCompressor:Update");
        wake.setReferenceCounted(false);
        registerReceiver(charger,new IntentFilter(Intent.ACTION_POWER_DISCONNECTED));registered=true;
        handler.postDelayed(expire, LEASE_MS);
        running = this;
    }
    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if(intent!=null && "STOP".equals(intent.getAction()))getSharedPreferences("wake",0).edit().putString("blocked",token).apply();
        if (intent == null || !"LEASE".equals(intent.getAction())) { stopSelf(); return START_NOT_STICKY; }
        token=intent.getStringExtra("token");
        if(token==null || token.length()>128 || token.equals(getSharedPreferences("wake",0).getString("blocked",""))){stopSelf();return START_NOT_STICKY;}
        if(!safeToWork()){stopSelf();return START_NOT_STICKY;}
        acquire();
        Log.i("QuestMapCompressorHelper", "CPU lease acquired/renewed for 120 seconds");
        return START_NOT_STICKY;
    }
    @Override public synchronized void onDestroy() {
        running = null;
        handler.removeCallbacks(expire);
        if(registered){unregisterReceiver(charger);registered=false;}
        if (wake != null && wake.isHeld()) wake.release();
        held = false; expires = 0;
        stopForeground(STOP_FOREGROUND_REMOVE);
        Log.i("QuestMapCompressorHelper", "CPU lease released");
        super.onDestroy();
    }
    @Override public IBinder onBind(Intent intent) { return null; }
}
