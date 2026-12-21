package io.github.webong.ext.system.mediatest;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Intent;
import android.os.IBinder;

public final class ProjectionService extends Service {
    static Runnable ready;

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        NotificationManager notifications = getSystemService(NotificationManager.class);
        notifications.createNotificationChannel(new NotificationChannel("projection", "Projection",
                NotificationManager.IMPORTANCE_LOW));
        Notification message = new Notification.Builder(this, "projection")
                .setContentTitle("Ext media fixture")
                .setSmallIcon(android.R.drawable.ic_media_play)
                .build();
        startForeground(1, message);
        Runnable callback = ready;
        ready = null;
        if (callback != null) callback.run();
        return START_NOT_STICKY;
    }

    @Override public IBinder onBind(Intent intent) { return null; }
}
