/* The C glue of the whisper package (docs/whisper.md): whisper.cpp's speech recognition and its
 * Silero voice activity detector, one call per function and no policy. libwhisper is loaded at run
 * time (dlopen) from the library the package's native/build.sh built (its absolute path compiled
 * in), or from RAE_WHISPER_LIBRARY. Models and detectors are small integers (0: none). Errors and
 * texts are kept, read with the _length / _copy pairs. */
#ifndef RAE_WHISPER_H
#define RAE_WHISPER_H

#include <stdint.h>

/* Load libwhisper: 0 when ready, -1 when not (the error says why) */
int64_t rae_whisper_load(void);
/* The folder the package was built into (its samples/ for the tests) */
int64_t rae_whisper_install_length(void);
void rae_whisper_install_copy(uint8_t* into);

/* A model from its file (`pathZ`, NUL-terminated; on the GPU when `gpu` and there is one): its
 * number, or 0 on failure */
int64_t rae_whisper_model_open(uint8_t* pathZ, int64_t gpu);
void rae_whisper_model_close(int64_t model);

/* Recognize `count` samples (16 kHz mono, -1..1): `languageZ` ("en", "fi", "auto"), `promptZ`
 * words it should expect ("" none), `threads` (0: its default). 0, or -1 on failure; the text in
 * rae_whisper_text_length / rae_whisper_text_copy */
int64_t rae_whisper_transcribe(int64_t model, float* samples, int64_t count, uint8_t* languageZ, uint8_t* promptZ, int64_t threads);
int64_t rae_whisper_text_length(void);
void rae_whisper_text_copy(uint8_t* into);

/* A voice activity detector (Silero, its ggml file at `pathZ`): its number, or 0 */
int64_t rae_whisper_vad_open(uint8_t* pathZ);
void rae_whisper_vad_close(int64_t vad);
/* The speech probabilities of `count` more samples (16 kHz; its state goes on from the last call
 * unless `reset`): how many (one each 512 samples), or -1; read with rae_whisper_vad_prob */
int64_t rae_whisper_vad_probs(int64_t vad, float* samples, int64_t count, int64_t reset);
double rae_whisper_vad_prob(int64_t vad, int64_t index);

int64_t rae_whisper_error_length(void);
void rae_whisper_error_copy(uint8_t* into);

#endif
