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
        boolean barsHidden = SDLActivity.mFullscreenModeActive;
        left = barsHidden ? 0 : insets.getSystemWindowInsetLeft();
        right = barsHidden ? 0 : insets.getSystemWindowInsetRight();
        top = barsHidden ? 0 : insets.getSystemWindowInsetTop();
        bottom = barsHidden ? 0 : insets.getSystemWindowInsetBottom();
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
