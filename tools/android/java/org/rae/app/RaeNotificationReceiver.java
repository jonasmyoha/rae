// lib/LocalNotification's receiver on Android (RaeLocalNotifications): an alarm's ring posts its
// notification on the app's channel (the same id replacing the one shown before) and forgets it;
// BOOT_COMPLETED arms again what is still to come. Declared by tools/android/gen-android.sh for an
// app that uses lib/LocalNotification.
package org.rae.app;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.os.Build;

public final class RaeNotificationReceiver extends BroadcastReceiver {
  static final String CHANNEL = "raeLocalNotifications";

  @Override
  public void onReceive(Context context, Intent intent) {
    String action = intent.getAction();
    if (Intent.ACTION_BOOT_COMPLETED.equals(action) || Intent.ACTION_MY_PACKAGE_REPLACED.equals(action)) {
      RaeLocalNotifications.rearmAll(context);
      return;
    }
    if (!RaeLocalNotifications.ACTION_RING.equals(action)) return;
    String id = intent.getStringExtra("id");
    if (id == null) return;
    context.getSharedPreferences(RaeLocalNotifications.PREFERENCES, Context.MODE_PRIVATE).edit().remove(id).commit();
    NotificationManager manager = (NotificationManager) context.getSystemService(Context.NOTIFICATION_SERVICE);
    Notification.Builder builder;
    if (Build.VERSION.SDK_INT >= 26) {
      if (manager.getNotificationChannel(CHANNEL) == null) {
        CharSequence name = context.getApplicationInfo().loadLabel(context.getPackageManager());
        manager.createNotificationChannel(new NotificationChannel(CHANNEL, name, NotificationManager.IMPORTANCE_DEFAULT));
      }
      builder = new Notification.Builder(context, CHANNEL);
    } else {
      builder = new Notification.Builder(context);
    }
    // a tap opens the app
    Intent launch = context.getPackageManager().getLaunchIntentForPackage(context.getPackageName());
    if (launch != null) {
      builder.setContentIntent(PendingIntent.getActivity(context, id.hashCode(), launch, PendingIntent.FLAG_IMMUTABLE));
    }
    int icon = context.getApplicationInfo().icon;
    builder.setSmallIcon(icon != 0 ? icon : android.R.drawable.ic_dialog_info)
        .setContentTitle(intent.getStringExtra("title"))
        .setContentText(intent.getStringExtra("body"))
        .setAutoCancel(true);
    manager.notify("rae:" + id, 0, builder.build());
  }
}
