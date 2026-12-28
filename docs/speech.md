# lib/Speech

`Speech` turns the microphone's words into text for a Rae program: its access (speech recognition
and the microphone, asked once, answered later) and a listening session whose text grows as the
person speaks, then ends with a final result.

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
