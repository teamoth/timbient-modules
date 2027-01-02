package com.timbient.modules;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.IBinder;
import android.os.PowerManager;
import org.libsdl.app.SDLActivity;

// Keeps the sound going while another app is in front, or the screen is off. Its notification has PAUSE (or PLAY) and QUIT
public class PlayService extends Service {
    private PowerManager.WakeLock lock;
    private static PlayService me; private static boolean paused = false;
    static void setPaused(boolean p) { paused = p; if (me != null) me.show(); }
    @Override public IBinder onBind(Intent i) { return null; }
    @Override public int onStartCommand(Intent i, int flags, int id) {
        if (i != null && "quit".equals(i.getAction())) { quit(); return START_NOT_STICKY; }
        if (i != null && "toggle".equals(i.getAction())) TimbientActivity.nativePhone(10);
        me = this; show(); return START_NOT_STICKY;
    }
    private void show() {
        NotificationManager nm = getSystemService(NotificationManager.class);
        nm.createNotificationChannel(new NotificationChannel("play", "Playing", NotificationManager.IMPORTANCE_LOW));
        PendingIntent open = PendingIntent.getActivity(this, 0, new Intent(this, TimbientActivity.class), PendingIntent.FLAG_IMMUTABLE);
        PendingIntent quit = PendingIntent.getService(this, 1, new Intent(this, PlayService.class).setAction("quit"), PendingIntent.FLAG_IMMUTABLE);
        PendingIntent toggle = PendingIntent.getService(this, 2, new Intent(this, PlayService.class).setAction("toggle"), PendingIntent.FLAG_IMMUTABLE);
        Notification n = new Notification.Builder(this, "play").setSmallIcon(R.drawable.ic_note).setContentTitle("Timbient Modules").setContentText(paused ? "Paused" : "Playing").setContentIntent(open).setOngoing(true)
            .addAction(new Notification.Action.Builder(null, paused ? "Play" : "Pause", toggle).build())
            .addAction(new Notification.Action.Builder(null, "Quit", quit).build()).build();
        startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK);
        if (lock == null) { lock = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "timbient:play"); lock.setReferenceCounted(false); }
        if (paused) { if (lock.isHeld()) lock.release(); } else lock.acquire();   // (paused: the phone may sleep)
    }
    private void quit() { stopForeground(STOP_FOREGROUND_REMOVE); SDLActivity.nativeSendQuit(); stopSelf(); }   // (the app saves its work, then goes)
    @Override public void onTaskRemoved(Intent i) { quit(); }
    @Override public void onDestroy() { me = null; if (lock != null && lock.isHeld()) lock.release(); super.onDestroy(); }
}
