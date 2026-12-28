# packages/onnx

`packages/onnx` runs ONNX models on the CPU through ONNX Runtime (MIT): float and int64 tensors
in, float tensors out. macOS (arm64) and Linux (x86-64, arm64). It is what text to speech
(packages/textToSpeech: OpenPhonemizer, Kokoro) runs its models on.

| function | what |
|---|---|
| `onnxOpen()` | load ONNX Runtime: "" when ready, else why not (done the first time a session opens) |
| `onnxVersion()` | ONNX Runtime's version |
| `onnxSessionOpen(path, threads)` | an `OnnxSession` of a model file (`error` says why when it did not open) |
| `onnxInputFloat(session, name, data, shape)`, `onnxInputInt64(...)` | an input for the next run (copied); "" when queued, else why not (a shape that does not hold its data) |
| `onnxRun(session, outputs)` | run with the inputs queued, keeping the named outputs; "" when it ran |
| `onnxOutputFloat(session, output)`, `onnxOutputShape(session, output)` | an output of the last run: its floats, its dimensions |
| `onnxSessionClose(session)` | close it (at most 16 are open at once) |

- **Fetched, never committed.** The package's native step (native/build.sh) downloads this
  platform's prebuilt ONNX Runtime (native/pin: the version and GitHub's SHA-256 of each archive)
  into the package cache, checks the hash, and installs the library, its C headers and its
  licences (licenses/: ONNX Runtime's LICENSE and ThirdPartyNotices.txt).
- **Loaded at run time.** The glue (native/rae_onnx_glue.c) is the only thing a program links: it
  loads ONNX Runtime with dlopen from the absolute path the native step installed it to
  (`RAE_ONNX_LIBRARY` names another), and takes its whole C API through one symbol,
  OrtGetApiBase. Nothing searches for the library, and no rpath is needed.
- **Licences** (checked 2026-12-28, ONNX Runtime 1.32.0): ONNX Runtime is MIT; of the 71
  notices it bundles, Apache-2.0, MIT, BSD, public domain and Zlib, Eigen under MPL-2.0 (used
  unchanged), and ISC and HPND for its Python tooling. No GPL or LGPL code is in the library.

Case 1811 runs a 168-byte model (C = A + B, and an int64 input cast to float) and its errors;
the same glue ran it on Linux arm64 and x86-64 in a container.
