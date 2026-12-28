# lib/Speech

`Speech` turns the microphone's words into text for a Rae program: its access (speech recognition
and the microphone, asked once, answered later) and a listening session whose text grows as the
person speaks, then ends with a final result. It also speaks text in the device's own voices
(see "Speaking" below).

| function | what |
|---|---|
| `speechAccess()` | `SpeechAccess`: `notAsked`, `restricted`, `denied`, `allowed`, `unavailable` (speech recognition and the microphone together) |
| `speechAskAccess()` | ask the person for both (iOS shows the app's purpose strings); each answer comes as a change |
| `createSpeechWatch()`, `speechChanged(watch)` | true once for every answer since the last call: the access answered, a new result |
| `speechStart(options)` | listen: `SpeechOptions { locale, hints, onDevice }`; a `SpeechStartResult` (`started`, or why not) |
| `speechResult()` | the newest `SpeechResult`: its text, whether it is final, and when final the error that ended it ("" none) |
| `speechStop()` | stop listening: the final result follows as a change |
| `speechCancel()` | stop and forget: no final result follows |
| `speechListening()`, `speechOnDeviceSupported(locale)` | whether it listens; whether a language recognizes on the device |
| `speechStartResultText(result)` | what a start's result means, for a person |

- **Partial, then final.** While it listens, every change of the text is a result (`final` false);
  when the person's words end (`speechStop`, or the recognizer ends by itself) one final result
  comes, with the text or the error. A new `speechStart` replaces a session that runs; its old
  results are dropped.
- **Hints.** `hints` are words more likely to be heard (names, commands: what a screen's buttons
  say). The recognizer still hears anything else.
- **On the device.** With `onDevice` (the default) recognition stays on the device where the
  language supports it (`speechOnDeviceSupported`); else Apple's servers recognize it.
- **It wakes the loop.** Every answer also wakes the frame loop (`EventLoop.wake`), so an idle
  loop runs no frames while it listens and the person is silent.
- **iOS audio.** While it listens the audio session plays and records: other audio ducks, the
  speaker stays the output, a Bluetooth headset's microphone works; it is given back when it stops.
- **Purpose strings.** Asking without them ends the program, so nothing is asked or started
  (`notDeclared`) unless the Info.plist has `NSSpeechRecognitionUsageDescription` and
  `NSMicrophoneUsageDescription`: tools/ios's `RAE_IOS_SPEECH_USAGE` (required for an app that
  uses lib/Speech) and `RAE_IOS_MICROPHONE_USAGE`; tools/macos/make-app.sh's
  `RAE_MACOS_SPEECH_USAGE` and `RAE_MACOS_MICROPHONE_USAGE`. A command-line program on macOS has
  no Info.plist, so it gets `notDeclared`.

On iOS and macOS this is Speech.framework (SFSpeechRecognizer, an
SFSpeechAudioBufferRecognitionRequest) fed by AVAudioEngine's input (runtime_speech_apple.h);
elsewhere speech recognition is `unavailable`. Case 1801 checks the answers of a program that may
not ask.

## Speaking

`speak` says a text in one of the device's voices (AVSpeechSynthesizer): offline, with no
permission, in the voices the device has.

| function | what |
|---|---|
| `speakAvailable()` | whether there is speech synthesis here |
| `speak(text, options)` | queue a text: `SpeakOptions { voice, rate, pitch, volume }`; a `SpeakStart` with the utterance's number (0 and an `error` when it is not spoken: no synthesis, no such voice) |
| `speakTakeEvents()` | the `SpeakEvent`s since the last call, in order: `started`, `range` (the bytes `start`, `length` of the text about to be spoken, a word at a time), `done` or `stopped`, each with its utterance's number |
| `speakStop()` | stop at once: what speaks and what waits are each answered `stopped` |
| `speaking()` | something speaks or waits |
| `speakVoices()` | the device's `SpeakVoice`s: `identifier`, `name`, `language`, `quality` (1 default, 2 enhanced, 3 premium) |
| `speechRunLoop(ms)` | for a program with no frame loop: run the main run loop until an answer comes or `ms` pass |
| `speakEventsLost()` | events dropped because nothing took them (over 512 waiting) |

- **The voice.** `voice` is an identifier from `speakVoices` (`com.apple.voice.compact.en-GB.Daniel`)
  or a language (`en-GB`, the device's voice for it); "" is the device's own. A voice that is not
  there is refused, not replaced.
- **The rate** is AVSpeechUtterance's: 0 slowest, 1 fastest, 0.5 the voice's own. `volume` 0 is
  silent but its events still come (case 1820 speaks so).
- **Ranges are bytes** of the UTF-8 text (converted from the NSString's UTF-16 range), so
  `text.sub(start:, len:)` is the word being spoken: a program can light it up.
- **Answers come on the main run loop**, which a frame loop runs (Gpu2d's wait); each also wakes the
  frame loop (`EventLoop.wake`). A command-line program waits with `speechRunLoop`.
- **iOS audio.** It speaks in the app's audio session, set as Rae's audio package's `spokenText`
  intent sets it (playback, the spoken-audio mode, other audio ducked), unless it is listening (play
  and record stays). After the last utterance the session is let go with others told; iOS refuses
  that while other audio of the program still runs, so it never cuts the audio package's sound.

On iOS and macOS this is AVSpeechSynthesizer with a delegate made at run time
(runtime_speech_apple.h); elsewhere `speakAvailable` is false and `speak` says there is no speech
synthesis here. Case 1820 speaks a sentence on macOS and checks its events (and on Linux that
nothing speaks).
