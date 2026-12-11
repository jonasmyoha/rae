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

  // The frame rate the app asks for (Gpu2d.setMaxFrameRate; 0: the display's fastest; -1: never
  // asked, the window's default). Set from C; applied to the window's display mode now and to the
  // surface whenever it changes.
  static volatile int askedFrameRate = -1;

  // From C (Gpu2d.setMaxFrameRate): the display mode of the screen's size whose refresh rate is the
  // lowest at or above `fps` (the fastest for 0, or when none is that fast), on the window and the
  // surface. The frame pacer holds a cap below the mode's rate.
  public static void preferFrameRate(final int fps) {
    askedFrameRate = fps;
    final android.app.Activity activity = (android.app.Activity) getContext();
    if (activity == null) {
      return;
    }
    activity.runOnUiThread(new Runnable() {
      @Override
      public void run() {
        applyFrameRate(activity);
      }
    });
  }

  // From C (Gpu2d.maxDisplayFrameRate): the fastest refresh rate of the display's modes of its
  // current size, rounded; 0 when not known
  public static int fastestRefreshRate() {
    android.view.Display display = currentDisplay((android.app.Activity) getContext());
    if (display == null) {
      return 0;
    }
    android.view.Display.Mode fastest = modeFor(display, 0);
    return fastest != null ? Math.round(fastest.getRefreshRate()) : 0;
  }

  static android.view.Display currentDisplay(android.app.Activity activity) {
    if (activity == null) {
      return null;
    }
    if (Build.VERSION.SDK_INT >= 30) {
      return activity.getDisplay();
    }
    return activity.getWindowManager().getDefaultDisplay();
  }

  // The mode for `fps` among the display's modes of its current size (see preferFrameRate)
  static android.view.Display.Mode modeFor(android.view.Display display, int fps) {
    android.view.Display.Mode current = display.getMode();
    android.view.Display.Mode fastest = null;
    android.view.Display.Mode enough = null;
    for (android.view.Display.Mode mode : display.getSupportedModes()) {
      if (mode.getPhysicalWidth() != current.getPhysicalWidth()
          || mode.getPhysicalHeight() != current.getPhysicalHeight()) {
        continue;
      }
      float rate = mode.getRefreshRate();
      if (fastest == null || rate > fastest.getRefreshRate()) {
        fastest = mode;
      }
      if (fps > 0 && rate + 0.5f >= fps && (enough == null || rate < enough.getRefreshRate())) {
        enough = mode;
      }
    }
    return enough != null ? enough : fastest;
  }

  static void applyFrameRate(android.app.Activity activity) {
    int fps = askedFrameRate;
    if (fps < 0) {
      return;
    }
    android.view.Display display = currentDisplay(activity);
    Window window = activity.getWindow();
    if (display == null || window == null) {
      return;
    }
    android.view.Display.Mode mode = modeFor(display, fps);
    if (mode == null) {
      return;
    }
    WindowManager.LayoutParams attributes = window.getAttributes();
    if (attributes.preferredDisplayModeId != mode.getModeId()) {
      attributes.preferredDisplayModeId = mode.getModeId();
      window.setAttributes(attributes);
    }
    applySurfaceFrameRate(fps > 0 ? fps : mode.getRefreshRate());
  }

  // Android 11 and later: the surface's own frame rate, which the display's refresh rate follows
  // where the system chooses it (adaptive refresh)
  static void applySurfaceFrameRate(float rate) {
    if (Build.VERSION.SDK_INT < 30) {
      return;
    }
    android.view.Surface surface = SDLActivity.getNativeSurface();
    if (surface == null || !surface.isValid()) {
      return;
    }
    try {
      surface.setFrameRate(rate, android.view.Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
    } catch (IllegalArgumentException | IllegalStateException error) {
      // a rate the surface does not take: the display mode alone holds it
    }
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

    // A surface made again (the app back in front, a rotation) takes the asked frame rate again
    @Override
    public void surfaceChanged(android.view.SurfaceHolder holder, int format, int width, int height) {
      super.surfaceChanged(holder, format, width, height);
      if (askedFrameRate >= 0 && getContext() instanceof android.app.Activity) {
        applyFrameRate((android.app.Activity) getContext());
      }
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
