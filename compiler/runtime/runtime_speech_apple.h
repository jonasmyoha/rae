/* Speech recognition, for lib/Speech: the microphone's words as text (SFSpeechRecognizer with an
 * SFSpeechAudioBufferRecognitionRequest fed by an AVAudioEngine tap on the input), on iOS and
 * macOS: on the device where the recognizer supports it, partial results while the person speaks
 * and the final one, hint words (contextualStrings), the permissions (speech recognition and the
 * microphone).
 *
 * Platform reason: Speech.framework and AVFoundation, through the Objective-C runtime (this header
 * is C), and their completion blocks, the only way they answer. Each rae_ext_Speech_* function
 * makes one call (or reads what a callback recorded); the callbacks only record (the access
 * answered, a result, an error) and wake the frame loop (rae_ext_EventLoop_wake); what an answer
 * means is Rae's.
 *
 * The recognizer's results come on the main queue (its default), the frame loop's. A session's
 * callbacks carry its number, so one from a session that was stopped and replaced is dropped. On
 * iOS the audio session is set to play and record, ducking other audio, for as long as it
 * listens, and given back when it stops.
 *
 * Asking without the purpose strings ends the program (iOS, and macOS for a program with a bundle),
 * so nothing is asked or started unless the program's Info.plist has NSSpeechRecognitionUsageDescription
 * and NSMicrophoneUsageDescription (rae_ext_Speech_start answers 2). Empty off Apple. Header-only:
 * included (`cheader`) by a program whose Rae imports lib/Speech; the compiler then links Speech and
 * AVFoundation. */
#ifndef RAE_RUNTIME_SPEECH_APPLE_H
#define RAE_RUNTIME_SPEECH_APPLE_H

#include <stdint.h>
#include <string.h>

#if defined(__APPLE__) && !defined(__wasm__) && !defined(__EMSCRIPTEN__)
#include <TargetConditionals.h>
#include <dispatch/dispatch.h>
#include <objc/message.h>
#include <objc/runtime.h>

void rae_ext_EventLoop_wake(void);

extern void* AVMediaTypeAudio;
#if TARGET_OS_IPHONE
extern void* AVAudioSessionCategoryPlayAndRecord;
extern void* AVAudioSessionModeDefault;
#endif

#define RAE_SPEECH_MSG(ret, ...) ((ret(*)(__VA_ARGS__))objc_msgSend)

static void* rae_speech_recognizer = NULL;
static char rae_speech_recognizer_locale[64];
static void* rae_speech_request = NULL;
static void* rae_speech_task = NULL;
static void* rae_speech_engine = NULL;
/* the session's number: callbacks of an older one are dropped */
static volatile int64_t rae_speech_session = 0;
static volatile int64_t rae_speech_listening = 0;
/* Every answer a callback recorded (the access, a result, an error): the frame loop compares it */
static volatile int64_t rae_speech_events = 0;
/* The newest text (partial or final), whether it is final, and the session's error */
static char rae_speech_text[16384];
static volatile int64_t rae_speech_text_length = 0;
static volatile int64_t rae_speech_final = 0;
static char rae_speech_error[1024];
static volatile int64_t rae_speech_error_length = 0;

static void* rae_speech_string(const char* text) {
  return RAE_SPEECH_MSG(void*, void*, SEL, const char*)((void*)objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), text);
}

static void rae_speech_copy(char* into, size_t size, volatile int64_t* length, void* nsString) {
  const char* text = nsString ? RAE_SPEECH_MSG(const char*, void*, SEL)(nsString, sel_registerName("UTF8String")) : NULL;
  size_t n = text ? strlen(text) : 0;
  if (n >= size) n = size - 1;
  if (n) memcpy(into, text, n);
  into[n] = 0;
  *length = (int64_t)n;
}

static void rae_speech_event(void) {
  rae_speech_events++;
  rae_ext_EventLoop_wake();
}

/* Whether this program may ask: its Info.plist says why it listens and why it recognizes speech */
static int rae_speech_may_ask(void) {
  void* bundle = RAE_SPEECH_MSG(void*, void*, SEL)((void*)objc_getClass("NSBundle"), sel_registerName("mainBundle"));
  if (!bundle) return 0;
  SEL key = sel_registerName("objectForInfoDictionaryKey:");
  void* speech = RAE_SPEECH_MSG(void*, void*, SEL, void*)(bundle, key, rae_speech_string("NSSpeechRecognitionUsageDescription"));
  void* microphone = RAE_SPEECH_MSG(void*, void*, SEL, void*)(bundle, key, rae_speech_string("NSMicrophoneUsageDescription"));
  return speech != NULL && microphone != NULL;
}

/* SFSpeechRecognizerAuthorizationStatus: 0 not asked, 1 denied, 2 restricted, 3 allowed; -1 without
 * the framework */
int64_t rae_ext_Speech_recognitionAccess(void) {
  Class recognizer = objc_getClass("SFSpeechRecognizer");
  if (!recognizer) return -1;
  return (int64_t)RAE_SPEECH_MSG(long, void*, SEL)((void*)recognizer, sel_registerName("authorizationStatus"));
}

/* AVAuthorizationStatus for audio: 0 not asked, 1 restricted, 2 denied, 3 allowed; -1 without it */
int64_t rae_ext_Speech_microphoneAccess(void) {
  Class device = objc_getClass("AVCaptureDevice");
  if (!device) return -1;
  return (int64_t)RAE_SPEECH_MSG(long, void*, SEL, void*)((void*)device, sel_registerName("authorizationStatusForMediaType:"), AVMediaTypeAudio);
}

/* Ask the person for speech recognition, then for the microphone (each answer arrives as an
 * event); 0 when it cannot be asked */
int64_t rae_ext_Speech_askAccess(void) {
  Class recognizer = objc_getClass("SFSpeechRecognizer");
  Class device = objc_getClass("AVCaptureDevice");
  if (!recognizer || !device || !rae_speech_may_ask()) return 0;
  void (^microphoneAnswered)(signed char) = ^(signed char granted) {
    (void)granted;
    dispatch_async(dispatch_get_main_queue(), ^{ rae_speech_event(); });
  };
  void (^speechAnswered)(long) = ^(long status) {
    (void)status;
    dispatch_async(dispatch_get_main_queue(), ^{
      rae_speech_event();
      RAE_SPEECH_MSG(void, void*, SEL, void*, void*)((void*)device, sel_registerName("requestAccessForMediaType:completionHandler:"),
                                                     AVMediaTypeAudio, (void*)microphoneAnswered);
    });
  };
  RAE_SPEECH_MSG(void, void*, SEL, void*)((void*)recognizer, sel_registerName("requestAuthorization:"), (void*)speechAnswered);
  return 1;
}

int64_t rae_ext_Speech_events(void) { return rae_speech_events; }

/* The recognizer of `locale` ("" the device's), kept while the locale stays the same */
static void* rae_speech_recognizer_for(const char* locale) {
  if (rae_speech_recognizer && strcmp(rae_speech_recognizer_locale, locale) == 0) return rae_speech_recognizer;
  if (rae_speech_recognizer) RAE_SPEECH_MSG(void, void*, SEL)(rae_speech_recognizer, sel_registerName("release"));
  rae_speech_recognizer = NULL;
  Class recognizerClass = objc_getClass("SFSpeechRecognizer");
  if (!recognizerClass) return NULL;
  void* allocated = RAE_SPEECH_MSG(void*, void*, SEL)((void*)recognizerClass, sel_registerName("alloc"));
  if (locale[0]) {
    void* nsLocale = RAE_SPEECH_MSG(void*, void*, SEL)((void*)objc_getClass("NSLocale"), sel_registerName("alloc"));
    nsLocale = RAE_SPEECH_MSG(void*, void*, SEL, void*)(nsLocale, sel_registerName("initWithLocaleIdentifier:"), rae_speech_string(locale));
    rae_speech_recognizer = RAE_SPEECH_MSG(void*, void*, SEL, void*)(allocated, sel_registerName("initWithLocale:"), nsLocale);
    RAE_SPEECH_MSG(void, void*, SEL)(nsLocale, sel_registerName("release"));
  } else {
    rae_speech_recognizer = RAE_SPEECH_MSG(void*, void*, SEL)(allocated, sel_registerName("init"));
  }
  size_t n = strlen(locale);
  if (n >= sizeof rae_speech_recognizer_locale) n = sizeof rae_speech_recognizer_locale - 1;
  memcpy(rae_speech_recognizer_locale, locale, n);
  rae_speech_recognizer_locale[n] = 0;
  return rae_speech_recognizer;
}

/* Whether `locale`'s recognizer can recognize on the device (no network) */
int64_t rae_ext_Speech_onDeviceSupported(uint8_t* locale, int64_t localeLength) {
  char name[64];
  size_t n = localeLength < (int64_t)sizeof name - 1 ? (size_t)localeLength : sizeof name - 1;
  memcpy(name, locale, n);
  name[n] = 0;
  void* recognizer = rae_speech_recognizer_for(name);
  if (!recognizer) return 0;
  return RAE_SPEECH_MSG(signed char, void*, SEL)(recognizer, sel_registerName("supportsOnDeviceRecognition")) ? 1 : 0;
}

/* The microphone's tap removed and the engine stopped; on iOS the audio session given back */
static void rae_speech_stop_audio(void) {
  if (rae_speech_engine) {
    void* input = RAE_SPEECH_MSG(void*, void*, SEL)(rae_speech_engine, sel_registerName("inputNode"));
    RAE_SPEECH_MSG(void, void*, SEL)(rae_speech_engine, sel_registerName("stop"));
    if (input) RAE_SPEECH_MSG(void, void*, SEL, unsigned long)(input, sel_registerName("removeTapOnBus:"), 0);
    RAE_SPEECH_MSG(void, void*, SEL)(rae_speech_engine, sel_registerName("release"));
    rae_speech_engine = NULL;
  }
  if (rae_speech_request) RAE_SPEECH_MSG(void, void*, SEL)(rae_speech_request, sel_registerName("endAudio"));
#if TARGET_OS_IPHONE
  void* session = RAE_SPEECH_MSG(void*, void*, SEL)((void*)objc_getClass("AVAudioSession"), sel_registerName("sharedInstance"));
  /* AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation: the ducked audio comes back */
  RAE_SPEECH_MSG(signed char, void*, SEL, signed char, unsigned long, void**)(session, sel_registerName("setActive:withOptions:error:"), 0, 1, NULL);
#endif
  rae_speech_listening = 0;
}

static void rae_speech_forget_session(void) {
  if (rae_speech_task) {
    RAE_SPEECH_MSG(void, void*, SEL)(rae_speech_task, sel_registerName("cancel"));
    RAE_SPEECH_MSG(void, void*, SEL)(rae_speech_task, sel_registerName("release"));
    rae_speech_task = NULL;
  }
  if (rae_speech_request) {
    RAE_SPEECH_MSG(void, void*, SEL)(rae_speech_request, sel_registerName("release"));
    rae_speech_request = NULL;
  }
}

/* Listen and recognize: `locale` ("" the device's), `hints` (`hintCount` words, each ended by a 0
 * byte), on the device when `onDevice` and the recognizer supports it. 0 started; 1 no
 * recognition here; 2 the Info.plist does not say why (it may not ask); 3 not allowed; 4 the
 * recognizer is not available now (its locale, the network); 5 the microphone did not start. */
int64_t rae_ext_Speech_start(uint8_t* locale, int64_t localeLength, uint8_t* hints, int64_t hintsLength, int64_t hintCount, int64_t onDevice) {
  Class requestClass = objc_getClass("SFSpeechAudioBufferRecognitionRequest");
  Class engineClass = objc_getClass("AVAudioEngine");
  if (!requestClass || !engineClass) return 1;
  if (!rae_speech_may_ask()) return 2;
  if (rae_ext_Speech_recognitionAccess() != 3 || rae_ext_Speech_microphoneAccess() != 3) return 3;
  char name[64];
  size_t n = localeLength < (int64_t)sizeof name - 1 ? (size_t)localeLength : sizeof name - 1;
  memcpy(name, locale, n);
  name[n] = 0;
  void* recognizer = rae_speech_recognizer_for(name);
  if (!recognizer || !RAE_SPEECH_MSG(signed char, void*, SEL)(recognizer, sel_registerName("isAvailable"))) return 4;
  /* a session that runs ends: this one replaces it */
  rae_speech_stop_audio();
  rae_speech_forget_session();
  rae_speech_session++;
  int64_t session = rae_speech_session;
  rae_speech_text_length = 0;
  rae_speech_text[0] = 0;
  rae_speech_final = 0;
  rae_speech_error_length = 0;
  rae_speech_error[0] = 0;

  void* request = RAE_SPEECH_MSG(void*, void*, SEL)((void*)requestClass, sel_registerName("alloc"));
  request = RAE_SPEECH_MSG(void*, void*, SEL)(request, sel_registerName("init"));
  RAE_SPEECH_MSG(void, void*, SEL, signed char)(request, sel_registerName("setShouldReportPartialResults:"), 1);
  if (onDevice && RAE_SPEECH_MSG(signed char, void*, SEL)(recognizer, sel_registerName("supportsOnDeviceRecognition")))
    RAE_SPEECH_MSG(void, void*, SEL, signed char)(request, sel_registerName("setRequiresOnDeviceRecognition:"), 1);
  if (RAE_SPEECH_MSG(signed char, void*, SEL, SEL)(request, sel_registerName("respondsToSelector:"), sel_registerName("setAddsPunctuation:")))
    RAE_SPEECH_MSG(void, void*, SEL, signed char)(request, sel_registerName("setAddsPunctuation:"), 1);
  if (hintCount > 0) {
    void* words = RAE_SPEECH_MSG(void*, void*, SEL)((void*)objc_getClass("NSMutableArray"), sel_registerName("array"));
    int64_t at = 0;
    for (int64_t i = 0; i < hintCount && at < hintsLength; i++) {
      const char* word = (const char*)hints + at;
      RAE_SPEECH_MSG(void, void*, SEL, void*)(words, sel_registerName("addObject:"), rae_speech_string(word));
      at += (int64_t)strlen(word) + 1;
    }
    RAE_SPEECH_MSG(void, void*, SEL, void*)(request, sel_registerName("setContextualStrings:"), words);
  }
  rae_speech_request = request;

#if TARGET_OS_IPHONE
  void* audioSession = RAE_SPEECH_MSG(void*, void*, SEL)((void*)objc_getClass("AVAudioSession"), sel_registerName("sharedInstance"));
  /* play and record, ducking other audio, out of the speaker, a Bluetooth headset's microphone too */
  unsigned long options = 2 /* DuckOthers */ | 4 /* AllowBluetoothHFP */ | 8 /* DefaultToSpeaker */;
  RAE_SPEECH_MSG(signed char, void*, SEL, void*, void*, unsigned long, void**)(audioSession, sel_registerName("setCategory:mode:options:error:"),
                                                                              AVAudioSessionCategoryPlayAndRecord, AVAudioSessionModeDefault, options, NULL);
  RAE_SPEECH_MSG(signed char, void*, SEL, signed char, unsigned long, void**)(audioSession, sel_registerName("setActive:withOptions:error:"), 1, 0, NULL);
#endif

  void* engine = RAE_SPEECH_MSG(void*, void*, SEL)((void*)engineClass, sel_registerName("alloc"));
  engine = RAE_SPEECH_MSG(void*, void*, SEL)(engine, sel_registerName("init"));
  rae_speech_engine = engine;
  void* input = RAE_SPEECH_MSG(void*, void*, SEL)(engine, sel_registerName("inputNode"));
  void* format = input ? RAE_SPEECH_MSG(void*, void*, SEL, unsigned long)(input, sel_registerName("outputFormatForBus:"), 0) : NULL;
  if (!input || !format || RAE_SPEECH_MSG(double, void*, SEL)(format, sel_registerName("sampleRate")) <= 0.0) {
    rae_speech_stop_audio();
    rae_speech_forget_session();
    return 5;
  }
  void (^tap)(void*, void*) = ^(void* buffer, void* when) {
    (void)when;
    if (session == rae_speech_session && rae_speech_request)
      RAE_SPEECH_MSG(void, void*, SEL, void*)(rae_speech_request, sel_registerName("appendAudioPCMBuffer:"), buffer);
  };
  RAE_SPEECH_MSG(void, void*, SEL, unsigned long, unsigned int, void*, void*)(input, sel_registerName("installTapOnBus:bufferSize:format:block:"),
                                                                             0, 1024, format, (void*)tap);
  RAE_SPEECH_MSG(void, void*, SEL)(engine, sel_registerName("prepare"));
  void* error = NULL;
  if (!RAE_SPEECH_MSG(signed char, void*, SEL, void**)(engine, sel_registerName("startAndReturnError:"), &error)) {
    rae_speech_stop_audio();
    rae_speech_forget_session();
    return 5;
  }
  void (^answered)(void*, void*) = ^(void* result, void* resultError) {
    if (session != rae_speech_session) return;
    int ended = 0;
    if (result) {
      void* transcription = RAE_SPEECH_MSG(void*, void*, SEL)(result, sel_registerName("bestTranscription"));
      void* text = transcription ? RAE_SPEECH_MSG(void*, void*, SEL)(transcription, sel_registerName("formattedString")) : NULL;
      rae_speech_copy(rae_speech_text, sizeof rae_speech_text, &rae_speech_text_length, text);
      if (RAE_SPEECH_MSG(signed char, void*, SEL)(result, sel_registerName("isFinal"))) ended = 1;
    }
    if (resultError && !ended) {
      void* words = RAE_SPEECH_MSG(void*, void*, SEL)(resultError, sel_registerName("localizedDescription"));
      rae_speech_copy(rae_speech_error, sizeof rae_speech_error, &rae_speech_error_length, words);
      ended = 1;
    }
    if (ended) {
      rae_speech_final = 1;
      rae_speech_stop_audio();
    }
    rae_speech_event();
  };
  void* task = RAE_SPEECH_MSG(void*, void*, SEL, void*, void*)(recognizer, sel_registerName("recognitionTaskWithRequest:resultHandler:"),
                                                              request, (void*)answered);
  rae_speech_task = task ? RAE_SPEECH_MSG(void*, void*, SEL)(task, sel_registerName("retain")) : NULL;
  rae_speech_listening = 1;
  return 0;
}

/* Stop listening: the audio ends, the final text follows as an event */
int64_t rae_ext_Speech_stop(void) {
  if (rae_speech_listening) rae_speech_stop_audio();
  return 0;
}

/* Stop and forget: no final text follows */
int64_t rae_ext_Speech_cancel(void) {
  rae_speech_session++;
  rae_speech_stop_audio();
  rae_speech_forget_session();
  return 0;
}

int64_t rae_ext_Speech_listening(void) { return rae_speech_listening; }
int64_t rae_ext_Speech_final(void) { return rae_speech_final; }
int64_t rae_ext_Speech_textLength(void) { return rae_speech_text_length; }
int64_t rae_ext_Speech_textByte(int64_t index) {
  return index >= 0 && index < rae_speech_text_length ? (uint8_t)rae_speech_text[index] : 0;
}
int64_t rae_ext_Speech_errorLength(void) { return rae_speech_error_length; }
int64_t rae_ext_Speech_errorByte(int64_t index) {
  return index >= 0 && index < rae_speech_error_length ? (uint8_t)rae_speech_error[index] : 0;
}

#endif
#endif
