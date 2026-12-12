// Android's half of lib/Haptics (runtime_haptics_android.h): a tap felt in the hand through the
// window's View.performHapticFeedback, which plays the device's own tuned effect for each constant,
// follows the system's touch-feedback setting (off: nothing plays) and needs no permission. The
// kinds are lib/Haptics's slots: 0 light, 1 medium, 2 heavy, 5 soft, 6 rigid impacts; 10 the
// selection tick; 20 success, 21 warning, 22 error. Each constant is the newest one the device's
// Android has for that kind, else an older one that feels close.
package org.rae.app;

import android.app.Activity;
import android.os.Build;
import android.provider.Settings;
import android.util.Log;
import android.view.HapticFeedbackConstants;
import android.view.View;

import org.libsdl.app.SDLActivity;

public final class RaeHaptics {
  private RaeHaptics() {}

  // The constant for `kind` on this device's Android, and its name for the log
  static int constantFor(int kind) {
    switch (kind) {
      case 0:  // light: a clock tick
        return HapticFeedbackConstants.CLOCK_TICK;
      case 1:  // medium: a key press
        return HapticFeedbackConstants.VIRTUAL_KEY;
      case 2:  // heavy: the long press
        return HapticFeedbackConstants.LONG_PRESS;
      case 5:  // soft: a keyboard tap
        return HapticFeedbackConstants.KEYBOARD_TAP;
      case 6:  // rigid: a context click (a sharp knock)
        return HapticFeedbackConstants.CONTEXT_CLICK;
      case 10:  // selection: a segment tick (Android 14), else a clock tick
        return Build.VERSION.SDK_INT >= 34 ? HapticFeedbackConstants.SEGMENT_TICK : HapticFeedbackConstants.CLOCK_TICK;
      case 20:  // success: confirm (Android 11), else a key press
        return Build.VERSION.SDK_INT >= 30 ? HapticFeedbackConstants.CONFIRM : HapticFeedbackConstants.VIRTUAL_KEY;
      case 21:  // warning: the long press
        return HapticFeedbackConstants.LONG_PRESS;
      case 22:  // error: reject (Android 11), else the long press
        return Build.VERSION.SDK_INT >= 30 ? HapticFeedbackConstants.REJECT : HapticFeedbackConstants.LONG_PRESS;
      default:
        return -1;
    }
  }

  static String constantName(int constant) {
    switch (constant) {
      case HapticFeedbackConstants.LONG_PRESS: return "LONG_PRESS";
      case HapticFeedbackConstants.VIRTUAL_KEY: return "VIRTUAL_KEY";
      case HapticFeedbackConstants.KEYBOARD_TAP: return "KEYBOARD_TAP";
      case HapticFeedbackConstants.CLOCK_TICK: return "CLOCK_TICK";
      case HapticFeedbackConstants.CONTEXT_CLICK: return "CONTEXT_CLICK";
      case HapticFeedbackConstants.CONFIRM: return "CONFIRM";
      case HapticFeedbackConstants.REJECT: return "REJECT";
      case HapticFeedbackConstants.SEGMENT_TICK: return "SEGMENT_TICK";
      default: return "constant " + constant;
    }
  }

  // From C: play `kind`; 1 when it is played (the window exists and the system's touch feedback is
  // on), 0 when nothing will be felt. The effect itself is played on the UI thread.
  public static int play(final int kind) {
    final int constant = constantFor(kind);
    final Activity activity = (Activity) SDLActivity.getContext();
    if (constant < 0 || activity == null) {
      return 0;
    }
    boolean enabled = Settings.System.getInt(activity.getContentResolver(), Settings.System.HAPTIC_FEEDBACK_ENABLED, 1) != 0;
    if (!enabled) {
      Log.i("rae", "[haptics] kind " + kind + ": the system's touch feedback is off, nothing played");
      return 0;
    }
    activity.runOnUiThread(new Runnable() {
      @Override
      public void run() {
        View view = activity.getWindow() != null ? activity.getWindow().getDecorView() : null;
        boolean played = view != null && view.performHapticFeedback(constant);
        Log.i("rae", "[haptics] kind " + kind + ": " + constantName(constant) + (played ? " played" : " not played"));
      }
    });
    return 1;
  }
}
