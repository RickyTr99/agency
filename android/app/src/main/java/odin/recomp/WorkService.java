package odin.recomp;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.IBinder;
import android.os.PowerManager;

import java.util.concurrent.TimeUnit;

/** Keeps the app and the processor awake while MainActivity copies or builds the game, also from the background. */
public final class WorkService extends Service {
    private static final String CHANNEL = "work";

    private PowerManager.WakeLock awake;

    @Override public void onCreate() {
        getSystemService(NotificationManager.class).createNotificationChannel(
                new NotificationChannel(CHANNEL, getString(R.string.working), NotificationManager.IMPORTANCE_LOW));
        startForeground(1, new Notification.Builder(this, CHANNEL).setSmallIcon(android.R.drawable.stat_sys_download)
                .setContentTitle(getString(R.string.working)).setOngoing(true)
                .setContentIntent(PendingIntent.getActivity(this, 0, getPackageManager()
                        .getLaunchIntentForPackage(getPackageName()), PendingIntent.FLAG_IMMUTABLE))
                .build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        awake = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "recomp:work");
        awake.acquire(TimeUnit.HOURS.toMillis(1));
    }

    @Override public int onStartCommand(Intent intent, int flags, int id) { return START_NOT_STICKY; }

    @Override public void onDestroy() { if (awake.isHeld()) awake.release(); }

    @Override public IBinder onBind(Intent intent) { return null; }
}
