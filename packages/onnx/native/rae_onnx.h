/* The C glue of the onnx package (docs/onnx.md): ONNX Runtime through its C API, one call per
 * function and no policy. ONNX Runtime is loaded at run time (dlopen) from the library the
 * package's native/build.sh installed (its absolute path compiled in), or from RAE_ONNX_LIBRARY;
 * its whole API comes through one symbol, OrtGetApiBase. Sessions are small integers (0: none).
 * A run takes the inputs queued since the last one (float or int64 tensors, each with its name
 * and shape) and keeps its outputs, which are read back by index. Errors are kept as text, read
 * with rae_onnx_error_length / rae_onnx_error_copy. */
#ifndef RAE_ONNX_H
#define RAE_ONNX_H

#include <stdint.h>

/* Load ONNX Runtime and make its environment: 0 when ready, -1 when not (the error says why) */
int64_t rae_onnx_open(void);
/* The ONNX Runtime version's text length (rae_onnx_version_copy copies it) */
int64_t rae_onnx_version_length(void);
void rae_onnx_version_copy(uint8_t* into);

/* A session from the model file at `pathZ` (NUL-terminated), `threads` intra-op threads (0: its
 * default): its number, or 0 on failure */
int64_t rae_onnx_session_open(uint8_t* pathZ, int64_t threads);
void rae_onnx_session_close(int64_t session);

/* Queue an input for the session's next run: its name (NUL-terminated), its elements (`count`)
 * and its shape (`rank` dimensions). The data is copied. 0, or -1 on failure */
int64_t rae_onnx_input_float(int64_t session, uint8_t* nameZ, float* data, int64_t count, int64_t* shape, int64_t rank);
int64_t rae_onnx_input_int64(int64_t session, uint8_t* nameZ, int64_t* data, int64_t count, int64_t* shape, int64_t rank);

/* Run with the queued inputs, asking for `outputCount` outputs whose names are `namesZ` (each
 * ended by a 0 byte): 0, or -1 on failure. The queued inputs are used up either way */
int64_t rae_onnx_run(int64_t session, uint8_t* namesZ, int64_t outputCount);

/* An output of the last run: its element count (-1: none), its rank and dimensions, its floats */
int64_t rae_onnx_output_count(int64_t session, int64_t output);
int64_t rae_onnx_output_rank(int64_t session, int64_t output);
int64_t rae_onnx_output_dimension(int64_t session, int64_t output, int64_t index);
int64_t rae_onnx_output_float(int64_t session, int64_t output, float* into, int64_t capacity);

int64_t rae_onnx_error_length(void);
void rae_onnx_error_copy(uint8_t* into);

#endif
