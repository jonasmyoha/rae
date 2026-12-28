# packages/whisper

Speech to text with [whisper.cpp](https://github.com/ggml-org/whisper.cpp) (MIT; ggml inside, MIT)
and its Silero voice activity detector (MIT): offline once its models are fetched, on Metal on
macOS and on the CPU on Linux.

| function | what |
|---|---|
| `whisperModel(name)` | a model's file: `large-v3-turbo` (1.6 GB, the one to speak to), `tiny.en` (78 MB, tests), `silero` (the detector, 0.9 MB); fetched with its SHA-256 into the cache the first time (packages/modelFiles; `RAE_WHISPER_MODELS` names the folder) |
| `whisperOpen(path, gpu)`, `whisperClose(model)` | a recognizer from a model file |
| `whisperTranscribe(model, samples, language, prompt, threads)` | the text of 16 kHz mono samples (-1..1); `prompt`: words to expect (names, commands) |
| `whisperVadOpen(path)`, `whisperVadProbs(vad, samples, reset)`, `whisperVadClose(vad)` | the detector: a speech probability each 512 samples (32 ms), its state going on between calls for streamed audio |
| `utteranceStep(cut, prob)`, `utteranceFlush(cut)` (whisper/Utterances) | where an utterance starts (three voiced frames, 0.3 s kept before) and ends (0.7 s of quiet; 30 s at most), pure |
| `whisperWavSamples(bytes)` | a 16-bit PCM WAV's samples |
| `whisperInstallFolder()` | where the native step built (its `samples/jfk.wav`) |

The native step (`native/build.sh`) downloads whisper.cpp's source (`native/pin`: v1.9.6 and its
SHA-256), builds it with CMake as shared libraries (no whisper.cpp file enters the repository), and
compiles a small C glue that loads libwhisper at run time (dlopen), so a program links only the
glue and whisper.cpp brings its own libraries and frameworks (Metal, Accelerate, libc++). It needs
cmake. Licences, checked 2026-12-28: whisper.cpp and ggml MIT; the backends this build leaves out
(SYCL, OpenVINO, KleidiAI) carry Apache-2.0 files; the models MIT (Whisper's weights, Silero VAD).

Case 1821 builds it, fetches tiny.en and the detector, finds the speech in whisper.cpp's sample
recording, transcribes it, and checks the utterance rules.

## packages/modelFiles

What fetching a model takes, for any package: `modelFolder(variable, name)` (the environment's
folder, else the user's cache) and `modelFilePath(file, folder)`: a `ModelFile` (its name, URL,
size, SHA-256) fetched with curl when it is missing and checked with the system's SHA-256 once
(a marker beside it holds the hash); a wrong file is an error that names it, never used.
`RAE_MODEL_FILES_QUIET=1` leaves out the note a fetch writes to stderr.
