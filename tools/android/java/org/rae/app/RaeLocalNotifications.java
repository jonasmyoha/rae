// Android's half of lib/LocalNotification's scheduling (docs/local-notifications.md,
// compiler/runtime/runtime_local_notification_android.h): a notification at a later moment, which
// rings with the app in the background or not running. Each one is an AlarmManager alarm whose
// PendingIntent (keyed by the id: the same id replaces the one before) reaches RaeNotificationReceiver,
// which posts it on the app's channel; what is still to come is kept in the app's private
// preferences, so the receiver re-arms it after a reboot (BOOT_COMPLETED).
//
// Platform reason: AlarmManager and notifications are Java only. Each method is one schedule,
// cancel or clear; when to ring and what an answer means are Rae's.
package org.rae.app;

import android.app.AlarmManager;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Build;
import java.nio.charset.StandardCharsets;
import java.util.Map;

public final class RaeLocalNotifications {
  static final String ACTION_RING = "org.rae.app.LOCAL_NOTIFICATION";
  static final String PREFERENCES = "raeLocalNotifications";
  // a kept one: its moment, its title and its body, joined by this
  static final String SEPARATOR = "\u0001";

  private RaeLocalNotifications() {}

  static String text(byte[] utf8) {
    return new String(utf8, StandardCharsets.UTF_8);
  }

  // The alarm's intent for `id` (its data names the id, so each id has its own PendingIntent)
  static PendingIntent ringIntent(Context context, String id, String title, String body, int flags) {
    Intent intent = new Intent(context, RaeNotificationReceiver.class);
    intent.setAction(ACTION_RING);
    intent.setData(Uri.parse("rae-notification:" + Uri.encode(id)));
    intent.putExtra("id", id);
    intent.putExtra("title", title);
    intent.putExtra("body", body);
    return PendingIntent.getBroadcast(context, id.hashCode(), intent, flags | PendingIntent.FLAG_IMMUTABLE);
  }

  // Exact where the app may (SCHEDULE_EXACT_ALARM granted, or before Android 12), else inexact;
  // both ring while the phone is idle
  static void arm(Context context, String id, long atEpochMs, String title, String body) {
    AlarmManager alarms = (AlarmManager) context.getSystemService(Context.ALARM_SERVICE);
    PendingIntent ring = ringIntent(context, id, title, body, PendingIntent.FLAG_UPDATE_CURRENT);
    boolean exact = Build.VERSION.SDK_INT < 31 || alarms.canScheduleExactAlarms();
    if (exact) {
      alarms.setExactAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, atEpochMs, ring);
    } else {
      alarms.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, atEpochMs, ring);
    }
  }

  // One notification `delayMs` from now: 1, or 0 when it could not be set
  public static int schedule(Context context, byte[] id, long delayMs, byte[] title, byte[] body) {
    try {
      String key = text(id);
      String titleText = text(title);
      String bodyText = text(body);
      long at = System.currentTimeMillis() + Math.max(delayMs, 0);
      context.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE).edit()
          .putString(key, at + SEPARATOR + titleText + SEPARATOR + bodyText).commit();
      arm(context, key, at, titleText, bodyText);
      return 1;
    } catch (Exception error) {
      return 0;
    }
  }

  static void disarm(Context context, String id) {
    PendingIntent ring = ringIntent(context, id, "", "", PendingIntent.FLAG_NO_CREATE);
    if (ring != null) {
      ((AlarmManager) context.getSystemService(Context.ALARM_SERVICE)).cancel(ring);
      ring.cancel();
    }
  }

  // Cancel the one still to come under `id`: 1
  public static int cancel(Context context, byte[] id) {
    String key = text(id);
    disarm(context, key);
    context.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE).edit().remove(key).commit();
    return 1;
  }

  // Cancel all those still to come: 1
  public static int cancelAll(Context context) {
    SharedPreferences kept = context.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE);
    for (String key : kept.getAll().keySet()) disarm(context, key);
    kept.edit().clear().commit();
    return 1;
  }

  // Remove those already shown: 1
  public static int clearDelivered(Context context) {
    ((NotificationManager) context.getSystemService(Context.NOTIFICATION_SERVICE)).cancelAll();
    return 1;
  }

  // After a reboot: every kept one armed again (one whose moment passed while the phone was off
  // rings at once)
  static void rearmAll(Context context) {
    SharedPreferences kept = context.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE);
    for (Map.Entry<String, ?> entry : kept.getAll().entrySet()) {
      String[] parts = String.valueOf(entry.getValue()).split(SEPARATOR, 3);
      if (parts.length < 3) continue;
      try {
        arm(context, entry.getKey(), Long.parseLong(parts[0]), parts[1], parts[2]);
      } catch (NumberFormatException ignored) {
      }
    }
  }
}
