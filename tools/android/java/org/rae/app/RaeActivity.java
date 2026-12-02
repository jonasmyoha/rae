// The app's activity: SDL's, plus the link that opened it (lib/AppLinks), the
// push notification whose tap opened it (lib/PushNotification), and the media
// keys handed to the system's media sessions.
//
// SDLActivity passes on only a link's path, and at launch before the event
// queue exists, and it does nothing with a link that arrives while the app
// runs. So this class hands the whole URL to libmain.so, at both moments.
package org.rae.app;

import android.content.Context;
import android.content.Intent;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Build;
import android.view.DisplayCutout;
import android.view.KeyEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.os.Bundle;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

public class RaeActivity extends SDLActivity {
  private static native void nativeOpenLink(String url);

  private static native void nativePushTapped(String payload);

  @Override
  protected void onCreate(Bundle savedInstanceState) {
    // Launched with the extra raeWake (a check run by adb on a device that is asleep): the screen
    // turns on and the app shows over the lock screen. Only when asked: an app opened by a person
    // never does it.
    if (Build.VERSION.SDK_INT >= 27 && getIntent() != null && getIntent().getBooleanExtra("raeWake", false)) {
      setShowWhenLocked(true);
      setTurnScreenOn(true);
    }
    // The whole screen, the display cutout too (SDL asks for it from Android 11 on only; the
    // safe area keeps the UI clear of it)
    Window window = getWindow();
    if (Build.VERSION.SDK_INT >= 28 && window != null) {
      WindowManager.LayoutParams attributes = window.getAttributes();
      attributes.layoutInDisplayCutoutMode =
          WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
      window.setAttributes(attributes);
    }
    super.onCreate(savedInstanceState);

    // A restored activity still holds the link it was opened with: that one
    // was handed over before.
    if (savedInstanceState == null) {
      deliverLink(getIntent());
      deliverPushTap(getIntent());
    }
  }

  @Override
  protected void onNewIntent(Intent intent) {
    super.onNewIntent(intent);
    setIntent(intent);
    deliverLink(intent);
    deliverPushTap(intent);
  }

  // SDL turns every key into a key event of its own, the media keys too (a
  // headset's button, a keyboard's play key), so they never reached a
  // MediaSession while the app was in front (packages/audio's
  // RaeAudioSession). They go to the system's media key handling, as for an
  // app that does not take them.
  @Override
  public boolean dispatchKeyEvent(KeyEvent event) {
    if (isMediaKey(event.getKeyCode())) {
      AudioManager manager = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
      if (manager != null) {
        manager.dispatchMediaKeyEvent(event);
        return true;
      }
    }
    return super.dispatchKeyEvent(event);
  }

  private static boolean isMediaKey(int code) {
    switch (code) {
      case KeyEvent.KEYCODE_MEDIA_PLAY:
      case KeyEvent.KEYCODE_MEDIA_PAUSE:
      case KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE:
      case KeyEvent.KEYCODE_HEADSETHOOK:
      case KeyEvent.KEYCODE_MEDIA_NEXT:
      case KeyEvent.KEYCODE_MEDIA_PREVIOUS:
      case KeyEvent.KEYCODE_MEDIA_STOP:
      case KeyEvent.KEYCODE_MEDIA_FAST_FORWARD:
      case KeyEvent.KEYCODE_MEDIA_REWIND:
        return true;
      default:
        return false;
    }
  }

  // A tap on a notification that Firebase showed (the app was in the background
  // or not running) starts this activity with the message's data keys as
  // extras, beside Firebase's own (google.*, gcm.*, from, collapse_key). The
  // data keys go on as a JSON object.
  private static void deliverPushTap(Intent intent) {
    Bundle extras = intent != null ? intent.getExtras() : null;
    if (extras == null || !extras.containsKey("google.message_id")) {
      return;
    }
    org.json.JSONObject payload = new org.json.JSONObject();
    for (String key : extras.keySet()) {
      if (key.startsWith("google.") || key.startsWith("gcm.") || key.equals("from") || key.equals("collapse_key")) {
        continue;
      }
      Object value = extras.get(key);
      try {
        payload.put(key, value != null ? value.toString() : org.json.JSONObject.NULL);
      } catch (org.json.JSONException error) {
        // a key the JSON cannot hold is left out
      }
    }
    try {
      nativePushTapped(payload.toString());
    } catch (UnsatisfiedLinkError error) {
      // the app does not use lib/PushNotification
    }
  }

  private static void deliverLink(Intent intent) {
    if (intent == null || !Intent.ACTION_VIEW.equals(intent.getAction())) {
      return;
    }
    Uri link = intent.getData();
    if (link == null) {
      return;
    }
    try {
      nativeOpenLink(link.toString());
    } catch (UnsatisfiedLinkError error) {
      // SDLActivity could not load libmain.so and shows its own error message
    }
  }

  // Which system bars show over the whole-screen app (tools/android/gen-android.sh
  // RAE_ANDROID_SYSTEM_BARS): 0 none (SDL's sticky immersive), 1 the status bar (the clock) with
  // the navigation bar hidden, 2 both. Set from C once the window exists (showSystemBars).
  static volatile int systemBarsMode = 0;

  // From C after SDL made its window (which set SDL's own window flags on this thread's queue):
  // the bars of `mode` shown over the app, the app laid out under them
  public static void showSystemBars(final int mode) {
    systemBarsMode = mode;
    final android.app.Activity activity = (android.app.Activity) getContext();
    if (activity == null) {
      return;
    }
    activity.runOnUiThread(new Runnable() {
      @Override
      public void run() {
        applySystemBars(activity);
      }
    });
  }

  static void applySystemBars(android.app.Activity activity) {
    if (systemBarsMode == 0) {
      return;
    }
    Window window = activity.getWindow();
    if (window == null) {
      return;
    }
    window.clearFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
    window.addFlags(WindowManager.LayoutParams.FLAG_DRAWS_SYSTEM_BAR_BACKGROUNDS);
    window.setStatusBarColor(android.graphics.Color.TRANSPARENT);
    window.setNavigationBarColor(android.graphics.Color.TRANSPARENT);
    int flags = View.SYSTEM_UI_FLAG_LAYOUT_STABLE
        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION;
    if (systemBarsMode == 1) {
      flags |= View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY;
    }
    window.getDecorView().setSystemUiVisibility(flags);
    View content = window.getDecorView();
    content.requestApplyInsets();
  }

  // Android brings the bars back as it likes (another app, the lock screen): set again whenever
  // the app is in front
  @Override
  public void onWindowFocusChanged(boolean hasFocus) {
    super.onWindowFocusChanged(hasFocus);
    if (hasFocus) {
      applySystemBars(this);
    }
  }

  // The safe area: the display cutout and the system bars while they show (none in immersive
  // mode), as an iPhone's. SDL's own (Android 11 and later) also counts the gesture areas (the
  // back swipe's edges, the home gesture's bottom), which cover nothing: 78 px off each side of a
  // 1080 px screen; and before Android 11 it sends none. SDL's handling still runs first (it tracks
  // the on-screen keyboard), then this one's insets replace its.
  @Override
  protected SDLSurface createSDLSurface(Context context) {
    return new RaeSurface(context);
  }

  static class RaeSurface extends SDLSurface {
    RaeSurface(Context context) {
      super(context);
    }

    @Override
    public WindowInsets onApplyWindowInsets(View view, WindowInsets insets) {
      WindowInsets answer = super.onApplyWindowInsets(view, insets);
      if (Build.VERSION.SDK_INT < 28) {
        return answer;
      }
      int left;
      int right;
      int top;
      int bottom;
      if (Build.VERSION.SDK_INT >= 30) {
        android.graphics.Insets shown = insets.getInsets(
            WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        left = shown.left;
        right = shown.right;
        top = shown.top;
        bottom = shown.bottom;
      } else {
        // Before Android 11 the system window insets keep the hidden bars' (SDL's immersive mode
        // lays out stable): on a Redmi Note 9 5G (Android 10) a bottom of 130 px with no
        // navigation bar shown. While the bars are hidden only the cutout counts.
        // With the bars shown over the app (showSystemBars) the shown ones count: the status bar
        // at the top, the navigation bar (bottom, or a side in landscape) with mode 2.
        boolean barsHidden = SDLActivity.mFullscreenModeActive && systemBarsMode == 0;
        boolean statusShown = !barsHidden;
        boolean navigationShown = !barsHidden && systemBarsMode != 1;
        left = navigationShown ? insets.getSystemWindowInsetLeft() : 0;
        right = navigationShown ? insets.getSystemWindowInsetRight() : 0;
        top = statusShown ? insets.getSystemWindowInsetTop() : 0;
        bottom = navigationShown ? insets.getSystemWindowInsetBottom() : 0;
        DisplayCutout cutout = insets.getDisplayCutout();
        if (cutout != null) {
          left = Math.max(left, cutout.getSafeInsetLeft());
          right = Math.max(right, cutout.getSafeInsetRight());
          top = Math.max(top, cutout.getSafeInsetTop());
          bottom = Math.max(bottom, cutout.getSafeInsetBottom());
        }
      }
      SDLActivity.onNativeInsetsChanged(left, right, top, bottom);
      return answer;
    }
  }
}
