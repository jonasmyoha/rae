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
#include <stdio.h>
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


/* ---- Speech synthesis: AVSpeechSynthesizer ----------------------------------------------------
 * The text spoken in a voice (an AVSpeechSynthesisVoice identifier, or a language such as en-GB),
 * at a rate, pitch and volume; utterances queue, each with the number Rae gave it. A delegate (a
 * class made here at run time, since this header is C) records each answer in a queue Rae
 * drains: started, the range of the text about to be spoken (in UTF-8 bytes, converted from the
 * NSString's UTF-16 range), done, stopped; each wakes the frame loop. Its answers come on the main
 * thread, so the program's run loop must run: a frame loop does; a program with none waits with
 * rae_ext_Speech_runLoop.
 *
 * On iOS it uses the app's audio session (usesApplicationAudioSession): before it speaks the
 * session is made playback with the spokenAudio mode, ducking other audio (as Rae's audio
 * package's spokenText intent), unless it is listening (play and record stays); after the last
 * utterance the session is let go with others told, which iOS refuses while other audio of the
 * program still runs (the audio package's engine, the recognizer's microphone). */
typedef struct { unsigned long location, length; } RaeSpeechRange;

typedef struct {
  int64_t kind; /* 0 started, 1 range, 2 done, 3 stopped */
  int64_t utterance;
  int64_t start;
  int64_t length;
} RaeSpeakEvent;

#define RAE_SPEAK_EVENTS 512
#define RAE_SPEAK_UTTERANCES 128
static void* rae_speak_synthesizer = NULL;
static void* rae_speak_delegate = NULL;
static RaeSpeakEvent rae_speak_events[RAE_SPEAK_EVENTS];
static volatile int64_t rae_speak_event_head = 0; /* next to write */
static volatile int64_t rae_speak_event_tail = 0; /* next to read */
static volatile int64_t rae_speak_events_lost = 0;
/* the utterances not yet done or stopped, with their numbers */
static void* rae_speak_utterance_object[RAE_SPEAK_UTTERANCES];
static int64_t rae_speak_utterance_id[RAE_SPEAK_UTTERANCES];
static int64_t rae_speak_pending = 0;
static int64_t rae_speak_next_id = 1;

static int64_t rae_speak_id_of(void* utterance) {
  for (int i = 0; i < RAE_SPEAK_UTTERANCES; i++)
    if (rae_speak_utterance_object[i] == utterance) return rae_speak_utterance_id[i];
  return 0;
}

static void rae_speak_forget(void* utterance) {
  for (int i = 0; i < RAE_SPEAK_UTTERANCES; i++) {
    if (rae_speak_utterance_object[i] == utterance) {
      RAE_SPEECH_MSG(void, void*, SEL)(utterance, sel_registerName("release"));
      rae_speak_utterance_object[i] = NULL;
      rae_speak_utterance_id[i] = 0;
      if (rae_speak_pending > 0) rae_speak_pending--;
    }
  }
}

static void rae_speak_record(int64_t kind, int64_t utterance, int64_t start, int64_t length) {
  if (rae_speak_event_head - rae_speak_event_tail >= RAE_SPEAK_EVENTS) {
    rae_speak_events_lost++;
  } else {
    RaeSpeakEvent* event = &rae_speak_events[rae_speak_event_head % RAE_SPEAK_EVENTS];
    event->kind = kind;
    event->utterance = utterance;
    event->start = start;
    event->length = length;
    rae_speak_event_head++;
  }
  rae_ext_EventLoop_wake();
}

/* The session let go once nothing more is to be said (iOS; it refuses while other audio runs) */
static void rae_speak_release_session(void) {
#if TARGET_OS_IPHONE
  if (rae_speak_pending > 0 || rae_speech_listening) return;
  void* session = RAE_SPEECH_MSG(void*, void*, SEL)((void*)objc_getClass("AVAudioSession"), sel_registerName("sharedInstance"));
  RAE_SPEECH_MSG(signed char, void*, SEL, signed char, unsigned long, void**)(session, sel_registerName("setActive:withOptions:error:"), 0, 1, NULL);
#endif
}

/* UTF-16 units of `text` before `units` as UTF-8 bytes */
static int64_t rae_speak_utf8_bytes(void* text, unsigned long units) {
  if (!text || units == 0) return 0;
  void* head = RAE_SPEECH_MSG(void*, void*, SEL, unsigned long)(text, sel_registerName("substringToIndex:"), units);
  return (int64_t)RAE_SPEECH_MSG(unsigned long, void*, SEL, unsigned long)(head, sel_registerName("lengthOfBytesUsingEncoding:"), 4 /* UTF-8 */);
}

static void rae_speak_did_start(void* self, SEL cmd, void* synthesizer, void* utterance) {
  (void)self; (void)cmd; (void)synthesizer;
  rae_speak_record(0, rae_speak_id_of(utterance), 0, 0);
}

static void rae_speak_will_speak(void* self, SEL cmd, void* synthesizer, RaeSpeechRange range, void* utterance) {
  (void)self; (void)cmd; (void)synthesizer;
  void* text = RAE_SPEECH_MSG(void*, void*, SEL)(utterance, sel_registerName("speechString"));
  int64_t start = rae_speak_utf8_bytes(text, range.location);
  int64_t end = rae_speak_utf8_bytes(text, range.location + range.length);
  rae_speak_record(1, rae_speak_id_of(utterance), start, end - start);
}

static void rae_speak_did_finish(void* self, SEL cmd, void* synthesizer, void* utterance) {
  (void)self; (void)cmd; (void)synthesizer;
  rae_speak_record(2, rae_speak_id_of(utterance), 0, 0);
  rae_speak_forget(utterance);
  rae_speak_release_session();
}

static void rae_speak_did_cancel(void* self, SEL cmd, void* synthesizer, void* utterance) {
  (void)self; (void)cmd; (void)synthesizer;
  rae_speak_record(3, rae_speak_id_of(utterance), 0, 0);
  rae_speak_forget(utterance);
  rae_speak_release_session();
}

/* The synthesizer and its delegate, made at the first use; NULL without AVFoundation's */
static void* rae_speak_synthesizer_get(void) {
  if (rae_speak_synthesizer) return rae_speak_synthesizer;
  Class synthesizerClass = objc_getClass("AVSpeechSynthesizer");
  if (!synthesizerClass) return NULL;
  Class delegateClass = objc_getClass("RaeSpeakDelegate");
  if (!delegateClass) {
    delegateClass = objc_allocateClassPair(objc_getClass("NSObject"), "RaeSpeakDelegate", 0);
    class_addMethod(delegateClass, sel_registerName("speechSynthesizer:didStartSpeechUtterance:"), (IMP)rae_speak_did_start, "v@:@@");
    class_addMethod(delegateClass, sel_registerName("speechSynthesizer:willSpeakRangeOfSpeechString:utterance:"), (IMP)rae_speak_will_speak,
                    "v@:@{_NSRange=QQ}@");
    class_addMethod(delegateClass, sel_registerName("speechSynthesizer:didFinishSpeechUtterance:"), (IMP)rae_speak_did_finish, "v@:@@");
    class_addMethod(delegateClass, sel_registerName("speechSynthesizer:didCancelSpeechUtterance:"), (IMP)rae_speak_did_cancel, "v@:@@");
    Protocol* protocol = objc_getProtocol("AVSpeechSynthesizerDelegate");
    if (protocol) class_addProtocol(delegateClass, protocol);
    objc_registerClassPair(delegateClass);
  }
  rae_speak_delegate = RAE_SPEECH_MSG(void*, void*, SEL)(RAE_SPEECH_MSG(void*, void*, SEL)((void*)delegateClass, sel_registerName("alloc")), sel_registerName("init"));
  void* synthesizer = RAE_SPEECH_MSG(void*, void*, SEL)((void*)synthesizerClass, sel_registerName("alloc"));
  rae_speak_synthesizer = RAE_SPEECH_MSG(void*, void*, SEL)(synthesizer, sel_registerName("init"));
  RAE_SPEECH_MSG(void, void*, SEL, void*)(rae_speak_synthesizer, sel_registerName("setDelegate:"), rae_speak_delegate);
#if TARGET_OS_IPHONE
  RAE_SPEECH_MSG(void, void*, SEL, signed char)(rae_speak_synthesizer, sel_registerName("setUsesApplicationAudioSession:"), 1);
#endif
  return rae_speak_synthesizer;
}

int64_t rae_ext_Speech_speakAvailable(void) { return objc_getClass("AVSpeechSynthesizer") ? 1 : 0; }

static void rae_speak_copy_name(char* into, size_t size, const uint8_t* text, int64_t length) {
  size_t n = length < (int64_t)size - 1 ? (size_t)(length < 0 ? 0 : length) : size - 1;
  if (n) memcpy(into, text, n);
  into[n] = 0;
}

/* Speak `text` (UTF-8) after what is queued: `voice` an identifier or a language ("" the
 * device's), `rate` 0..1 (AVSpeechUtterance's; 0.5 its default), `pitch` 0.5..2, `volume` 0..1.
 * The utterance's number (its events carry it); 0 no synthesis here; -1 no such voice; -2 too
 * much queued. */
int64_t rae_ext_Speech_speak(uint8_t* text, int64_t textLength, uint8_t* voice, int64_t voiceLength, double rate, double pitch, double volume) {
  void* synthesizer = rae_speak_synthesizer_get();
  if (!synthesizer) return 0;
  int slot = -1;
  for (int i = 0; i < RAE_SPEAK_UTTERANCES; i++)
    if (!rae_speak_utterance_object[i]) { slot = i; break; }
  if (slot < 0) return -2;
  char voiceName[256];
  rae_speak_copy_name(voiceName, sizeof voiceName, voice, voiceLength);
  void* chosen = NULL;
  if (voiceName[0]) {
    Class voiceClass = objc_getClass("AVSpeechSynthesisVoice");
    chosen = RAE_SPEECH_MSG(void*, void*, SEL, void*)((void*)voiceClass, sel_registerName("voiceWithIdentifier:"), rae_speech_string(voiceName));
    if (!chosen) chosen = RAE_SPEECH_MSG(void*, void*, SEL, void*)((void*)voiceClass, sel_registerName("voiceWithLanguage:"), rae_speech_string(voiceName));
    if (!chosen) return -1;
  }
  void* nsText = RAE_SPEECH_MSG(void*, void*, SEL)((void*)objc_getClass("NSString"), sel_registerName("alloc"));
  nsText = RAE_SPEECH_MSG(void*, void*, SEL, const void*, unsigned long, unsigned long)(nsText, sel_registerName("initWithBytes:length:encoding:"),
                                                                                      text, (unsigned long)(textLength < 0 ? 0 : textLength), 4);
  if (!nsText) return -3;
  void* utterance = RAE_SPEECH_MSG(void*, void*, SEL)((void*)objc_getClass("AVSpeechUtterance"), sel_registerName("alloc"));
  utterance = RAE_SPEECH_MSG(void*, void*, SEL, void*)(utterance, sel_registerName("initWithString:"), nsText);
  RAE_SPEECH_MSG(void, void*, SEL)(nsText, sel_registerName("release"));
  if (chosen) RAE_SPEECH_MSG(void, void*, SEL, void*)(utterance, sel_registerName("setVoice:"), chosen);
  RAE_SPEECH_MSG(void, void*, SEL, float)(utterance, sel_registerName("setRate:"), (float)rate);
  RAE_SPEECH_MSG(void, void*, SEL, float)(utterance, sel_registerName("setPitchMultiplier:"), (float)pitch);
  RAE_SPEECH_MSG(void, void*, SEL, float)(utterance, sel_registerName("setVolume:"), (float)volume);
  int64_t id = rae_speak_next_id++;
  rae_speak_utterance_object[slot] = utterance; /* kept (alloc) until done or stopped */
  rae_speak_utterance_id[slot] = id;
  rae_speak_pending++;
#if TARGET_OS_IPHONE
  if (!rae_speech_listening) {
    extern void* AVAudioSessionCategoryPlayback;
    extern void* AVAudioSessionModeSpokenAudio;
    void* session = RAE_SPEECH_MSG(void*, void*, SEL)((void*)objc_getClass("AVAudioSession"), sel_registerName("sharedInstance"));
    /* DuckOthers | InterruptSpokenAudioAndMixWithOthers */
    RAE_SPEECH_MSG(signed char, void*, SEL, void*, void*, unsigned long, void**)(session, sel_registerName("setCategory:mode:options:error:"),
                                                                                AVAudioSessionCategoryPlayback, AVAudioSessionModeSpokenAudio, 0x2 | 0x11, NULL);
    RAE_SPEECH_MSG(signed char, void*, SEL, signed char, unsigned long, void**)(session, sel_registerName("setActive:withOptions:error:"), 1, 0, NULL);
  }
#endif
  RAE_SPEECH_MSG(void, void*, SEL, void*)(synthesizer, sel_registerName("speakUtterance:"), utterance);
  return id;
}

/* Stop now: what speaks and what is queued; each is answered stopped */
int64_t rae_ext_Speech_speakStop(void) {
  if (rae_speak_synthesizer)
    RAE_SPEECH_MSG(signed char, void*, SEL, long)(rae_speak_synthesizer, sel_registerName("stopSpeakingAtBoundary:"), 0 /* immediate */);
  return 0;
}

int64_t rae_ext_Speech_speaking(void) {
  if (!rae_speak_synthesizer) return 0;
  return RAE_SPEECH_MSG(signed char, void*, SEL)(rae_speak_synthesizer, sel_registerName("isSpeaking")) || rae_speak_pending > 0 ? 1 : 0;
}

/* The next recorded event into the four fields (kind, utterance, start, length) read one at a
 * time: rae_ext_Speech_speakEventNext moves to it (0 none) */
int64_t rae_ext_Speech_speakEventNext(void) {
  if (rae_speak_event_tail >= rae_speak_event_head) return 0;
  rae_speak_event_tail++;
  return 1;
}
static RaeSpeakEvent* rae_speak_current(void) { return &rae_speak_events[(rae_speak_event_tail - 1) % RAE_SPEAK_EVENTS]; }
int64_t rae_ext_Speech_speakEventKind(void) { return rae_speak_event_tail > 0 ? rae_speak_current()->kind : -1; }
int64_t rae_ext_Speech_speakEventUtterance(void) { return rae_speak_event_tail > 0 ? rae_speak_current()->utterance : 0; }
int64_t rae_ext_Speech_speakEventStart(void) { return rae_speak_event_tail > 0 ? rae_speak_current()->start : 0; }
int64_t rae_ext_Speech_speakEventLength(void) { return rae_speak_event_tail > 0 ? rae_speak_current()->length : 0; }
int64_t rae_ext_Speech_speakEventsLost(void) { return rae_speak_events_lost; }

/* The device's voices: their count, then each one's identifier, name and language ("\n"-ended
 * fields) and quality (1 default, 2 enhanced, 3 premium) into a text Rae reads byte by byte */
static char rae_speak_voice_text[65536];
static int64_t rae_speak_voice_text_length = 0;
int64_t rae_ext_Speech_voicesRead(void) {
  rae_speak_voice_text_length = 0;
  Class voiceClass = objc_getClass("AVSpeechSynthesisVoice");
  if (!voiceClass) return 0;
  void* voices = RAE_SPEECH_MSG(void*, void*, SEL)((void*)voiceClass, sel_registerName("speechVoices"));
  unsigned long count = RAE_SPEECH_MSG(unsigned long, void*, SEL)(voices, sel_registerName("count"));
  int64_t written = 0;
  for (unsigned long i = 0; i < count; i++) {
    void* voice = RAE_SPEECH_MSG(void*, void*, SEL, unsigned long)(voices, sel_registerName("objectAtIndex:"), i);
    const char* fields[3];
    const char* names[3] = {"identifier", "name", "language"};
    for (int f = 0; f < 3; f++) {
      void* value = RAE_SPEECH_MSG(void*, void*, SEL)(voice, sel_registerName(names[f]));
      fields[f] = value ? RAE_SPEECH_MSG(const char*, void*, SEL)(value, sel_registerName("UTF8String")) : "";
    }
    long quality = RAE_SPEECH_MSG(long, void*, SEL)(voice, sel_registerName("quality"));
    char line[1024];
    int n = snprintf(line, sizeof line, "%s\n%s\n%s\n%ld\n", fields[0], fields[1], fields[2], quality);
    if (n <= 0 || rae_speak_voice_text_length + n >= (int64_t)sizeof rae_speak_voice_text) break;
    memcpy(rae_speak_voice_text + rae_speak_voice_text_length, line, (size_t)n);
    rae_speak_voice_text_length += n;
    written++;
  }
  return written;
}
int64_t rae_ext_Speech_voicesTextLength(void) { return rae_speak_voice_text_length; }
int64_t rae_ext_Speech_voicesTextByte(int64_t index) {
  return index >= 0 && index < rae_speak_voice_text_length ? (uint8_t)rae_speak_voice_text[index] : 0;
}

/* Run the main run loop for at most `ms` milliseconds, or until an answer was recorded: for a
 * program with no frame loop, where the synthesizer's and recognizer's answers otherwise never
 * come. 1 when an answer came */
int64_t rae_ext_Speech_runLoop(int64_t ms) {
  int64_t speakBefore = rae_speak_event_head;
  int64_t speechBefore = rae_speech_events;
  void* loop = RAE_SPEECH_MSG(void*, void*, SEL)((void*)objc_getClass("NSRunLoop"), sel_registerName("currentRunLoop"));
  void* mode = rae_speech_string("kCFRunLoopDefaultMode");
  for (int64_t waited = 0; waited < ms; waited += 20) {
    void* until = RAE_SPEECH_MSG(void*, void*, SEL, double)((void*)objc_getClass("NSDate"), sel_registerName("dateWithTimeIntervalSinceNow:"), 0.02);
    RAE_SPEECH_MSG(signed char, void*, SEL, void*, void*)(loop, sel_registerName("runMode:beforeDate:"), mode, until);
    if (rae_speak_event_head != speakBefore || rae_speech_events != speechBefore) return 1;
  }
  return 0;
}

#endif
#endif
