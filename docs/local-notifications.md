# Local notifications (lib/LocalNotification)

A system notification at a later time, which rings also with the app in the background or not
running. On iOS it is UNUserNotificationCenter. On Android it is an AlarmManager alarm whose receiver
posts the notification (below); the ask there is the `POST_NOTIFICATIONS` question of Android 13 and
later, which push notifications share (docs/push-notifications.md).

```rae
open LocalNotification

localNotificationAsk()
localNotificationSchedule(id: "task1", atEpochMs: when, title: "Milk", body: "Buy it")
localNotificationCancel(id: "task1")
localNotificationCancelAll()
localNotificationClearDelivered()
if let allowed: Bool = localNotificationAllowed() { ... }
```

| call | what it does |
|---|---|
| `localNotificationAsk()` | asks the person the first time, without waiting; afterward the system answers from what they chose |
| `localNotificationSchedule(id:, atEpochMs:, title:, body:)` | one notification at that wall-clock moment, with the default sound |
| `localNotificationCancel(id:)` | cancels that one, if it is still to come |
| `localNotificationCancelAll()` | cancels all those still to come |
| `localNotificationClearDelivered()` | removes those in Notification Center, for when the app comes back |
| `localNotificationAllowed()` | `true`, `false` when the person said no, `none` when no ask has been answered in this run |

Each but the last answers true when the system was asked.

## What to expect

- **The moment is by the real clock, never `RAE_NOW`,** since the phone rings by its own clock. A
  moment in the past schedules nothing and answers false.
- **The same id replaces** the one still to come.
- **While the app is in the foreground the system shows nothing.** That is iOS's default for an app
  with no delegate, and such a notification does not reach Notification Center either. So an app
  shows its own alarm while it runs. A program that imports lib/PushNotification has a delegate,
  which keeps this the same (docs/push-notifications.md).
- **Ask first. What is scheduled after an ask and before its answer is held,** in order with any
  cancel, and added when the answer comes; it still rings at its moment, and one whose moment passes
  while the question is open is dropped. It is held in memory, so ending the app during the question
  loses it. Ask at each start: a schedule with no ask before it in this run is not held, and on a
  fresh install the system, as far as known, refuses it.
- **`true` does not mean it will ring.** If the person said no, or was not asked yet, the system
  shows nothing. `localNotificationAllowed()` tells an app when to say so; asking again when the app
  comes back picks up a change made in Settings, without showing the question again. Focus modes
  such as Sleep can hide the banner and the sound; the notification still reaches Notification Center.
- **The trigger is a length of time from now,** so it rings at that moment even if the person
  changes the time zone. iOS keeps the 64 soonest pending notifications of an app.
- iOS needs no purpose string for this. `tools/ios/gen-ios.sh` links UserNotifications for an app
  whose C includes the shim, `runtime_local_notification_apple.h`.

## Android

`localNotificationSchedule` keeps the id, its moment, title and body in the app's private
preferences and sets an `AlarmManager` alarm for the moment
(`tools/android/java/org/rae/app/RaeLocalNotifications.java`, reached through
`runtime_local_notification_android.h`, one JNI call a function). Each id has its own
`PendingIntent`, so the same id replaces the one before. When the alarm rings,
`RaeNotificationReceiver` posts the notification (the app's icon, title and body, a tap opens the app)
on the app's channel (`raeLocalNotifications`, named after the app) and forgets it.
`localNotificationCancel` / `CancelAll` remove the alarms and what was kept;
`localNotificationClearDelivered` removes those shown.

- Exact or not: an exact alarm (`setExactAndAllowWhileIdle`) where the app may set one, an inexact
  one (`setAndAllowWhileIdle`, which the system may move by minutes when the phone is idle)
  otherwise. Android 12 and later let an app set exact alarms only with `SCHEDULE_EXACT_ALARM`,
  which Google Play allows only for apps whose core is timing (an alarm clock, a calendar). An app
  that needs the minute asks for it with `RAE_ANDROID_PERMISSIONS=SCHEDULE_EXACT_ALARM`; a game's
  "your chest is ready" does not.
- After a reboot `RaeNotificationReceiver` (on `BOOT_COMPLETED`, and on `MY_PACKAGE_REPLACED` after an
  update) arms every kept one again; one whose moment passed while the phone was off rings at once.
  `tools/android/gen-android.sh` declares the receiver and `RECEIVE_BOOT_COMPLETED` for an app whose C
  includes the shim. A force stop (Settings, or `am force-stop`) removes an app's alarms until it runs
  again; going to the background or swiping it away does not.
- Android shows a notification also while the app is in the foreground (iOS shows nothing then).
- Without the `POST_NOTIFICATIONS` answer yes (Android 13 and later), the alarms ring but nothing
  shows.

## Other targets

Elsewhere (the Mac, the web) every call does nothing and answers false, and
`localNotificationAllowed()` answers `none`. In a headless run (`RAE_UI_HEADLESS`,
`RAE_SDL_HEADLESS_MS` or `RAE_HEADLESS_FRAMES`) they answer the same and log a line a test can see:
`[local-notification] schedule <id> at <ms>`.

## Checks

Cases 1352 and 1353 hold the plain parts. Only a phone can show one ringing, so
`checks/localNotification` is for that:

```sh
RAE_IOS_TEAM=<team> sh tools/ios/run-ios.sh checks/localNotification
```

Delete the app from the phone first, so the question shows again. The check schedules while the
question is open. Tap Allow within 45 s, end the app, and look 45 s after it started: "rang with the
app closed" and "replaced, the new one" must be there at that moment, and neither line starting with
WRONG. The screen is gray until the answer, then green for yes and red for no.

On Android (`sh tools/android/gen-android.sh checks/localNotification`, install, allow notifications,
start it, go to the home screen) it schedules 10 s ahead (`RAE_CHECK_DELAY_SECONDS` another). On
the API 35 emulator (2026-12-04, no exact-alarm permission, so inexact alarms): with the app in the
background, "rang with the app closed" and "replaced, the new one" were posted within 14 s, the
cancelled one and the past one not. Started with `--es raeEnv "'RAE_CHECK_DELAY_SECONDS=90'"` and
the emulator rebooted at once: both rang after the boot, from the alarms the receiver armed again
(the boot broadcast reached the app about 15 s after the boot).

Run on an iPhone on a fresh install (2026-11-05). Requests scheduled while the question was open, then
Allow and the app sent to the background: "rang with the app closed" and "replaced, the new one" rang,
and neither line starting with WRONG. With Don't Allow the app logged `answered false`. A request added
during the question with no hold was not tried, so "as far as known" above stays.
