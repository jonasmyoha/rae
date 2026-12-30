/* The AAC decoder on Windows (docs/audio-design.md §7.3), the same calls as
 * Apple's AudioConverter. Platform reason: Media Foundation's AAC decoder, a COM
 * object of Windows' own (CLSID_CMSAACDecMFT): one packet in, its samples out.
 * mfplat and ole32 are loaded at run time, so a program links nothing new.
 * Part of rae_audio_glue.c, which includes it once. */
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <initguid.h>
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <pthread.h>

DEFINE_GUID(RAE_CLSID_AacDecoder, 0x32d186a7, 0x218f, 0x4c75, 0x88, 0x76, 0xdd, 0x77, 0x27, 0x3a, 0x89, 0x99);

static struct {
  HRESULT(WINAPI* initialize)(LPVOID, DWORD);
  HRESULT(WINAPI* create)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
  HRESULT(WINAPI* startup)(ULONG, DWORD);
  HRESULT(WINAPI* mediaType)(IMFMediaType**);
  HRESULT(WINAPI* sample)(IMFSample**);
  HRESULT(WINAPI* buffer)(DWORD, IMFMediaBuffer**);
  int ready;
} g_rae_aac;
static pthread_once_t g_rae_aac_once = PTHREAD_ONCE_INIT;

static void rae_aac_load(void) {
  HMODULE com = LoadLibraryA("ole32.dll");
  HMODULE media = LoadLibraryA("mfplat.dll"); /* not in every edition of Windows */
  if (!com || !media) return;
  *(void**)&g_rae_aac.initialize = (void*)GetProcAddress(com, "CoInitializeEx");
  *(void**)&g_rae_aac.create = (void*)GetProcAddress(com, "CoCreateInstance");
  *(void**)&g_rae_aac.startup = (void*)GetProcAddress(media, "MFStartup");
  *(void**)&g_rae_aac.mediaType = (void*)GetProcAddress(media, "MFCreateMediaType");
  *(void**)&g_rae_aac.sample = (void*)GetProcAddress(media, "MFCreateSample");
  *(void**)&g_rae_aac.buffer = (void*)GetProcAddress(media, "MFCreateMemoryBuffer");
  g_rae_aac.ready = g_rae_aac.initialize && g_rae_aac.create && g_rae_aac.startup && g_rae_aac.mediaType &&
                    g_rae_aac.sample && g_rae_aac.buffer &&
                    SUCCEEDED(g_rae_aac.startup(MF_VERSION, MFSTARTUP_LITE));
}

typedef struct {
  IMFTransform* transform;
  int64_t sample_rate;
  int64_t channels;
} RaeAacDecoder;

int64_t rae_audio_aac_open(int64_t sample_rate, int64_t channels) {
  pthread_once(&g_rae_aac_once, rae_aac_load);
  if (!g_rae_aac.ready || channels <= 0) return 0;
  RaeAacDecoder* decoder = (RaeAacDecoder*)calloc(1, sizeof(RaeAacDecoder));
  if (!decoder) return 0;
  decoder->sample_rate = sample_rate;
  decoder->channels = channels;
  g_rae_aac.initialize(NULL, COINIT_MULTITHREADED); /* a thread that already has COM keeps its kind */
  if (FAILED(g_rae_aac.create(&RAE_CLSID_AacDecoder, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform,
                              (void**)&decoder->transform))) {
    free(decoder);
    return 0;
  }
  return (int64_t)(intptr_t)decoder;
}

/* Of the outputs the decoder offers, 32-bit float with the stream's channels */
static int rae_aac_choose_output(RaeAacDecoder* decoder) {
  for (DWORD i = 0;; i++) {
    IMFMediaType* type = NULL;
    if (FAILED(IMFTransform_GetOutputAvailableType(decoder->transform, 0, i, &type))) return 0;
    GUID format = {0};
    UINT32 channels = 0;
    IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &format);
    IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &channels);
    int fits = IsEqualGUID(&format, &MFAudioFormat_Float) && channels == decoder->channels;
    int taken = fits && SUCCEEDED(IMFTransform_SetOutputType(decoder->transform, 0, type, 0));
    IMFMediaType_Release(type);
    if (taken) return 1;
  }
}

/* The AudioSpecificConfig, which this decoder wants with the stream's format */
int64_t rae_audio_aac_set_cookie(int64_t converter, uint8_t* cookie, int64_t size) {
  RaeAacDecoder* decoder = (RaeAacDecoder*)(intptr_t)converter;
  /* HEAACWAVEINFO after its WAVEFORMATEX: payload type 0 (raw packets), then zeros */
  uint8_t info[12 + 64] = {0};
  IMFMediaType* type = NULL;
  if (!decoder || !cookie || size < 2 || size > 64 || FAILED(g_rae_aac.mediaType(&type))) return 0;
  info[2] = 0xfe; /* the profile and level: not said */
  memcpy(info + 12, cookie, (size_t)size);
  IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
  IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFAudioFormat_AAC);
  IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)decoder->sample_rate);
  IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, (UINT32)decoder->channels);
  IMFMediaType_SetUINT32(type, &MF_MT_AAC_PAYLOAD_TYPE, 0);
  IMFMediaType_SetBlob(type, &MF_MT_USER_DATA, info, (UINT32)(12 + size));
  HRESULT set = IMFTransform_SetInputType(decoder->transform, 0, type, 0);
  IMFMediaType_Release(type);
  return SUCCEEDED(set) && rae_aac_choose_output(decoder);
}

/* A sample holding `size` bytes (copied from `bytes` when there are any) */
static IMFSample* rae_aac_sample(const uint8_t* bytes, DWORD size) {
  IMFSample* sample = NULL;
  IMFMediaBuffer* buffer = NULL;
  if (FAILED(g_rae_aac.sample(&sample))) return NULL;
  if (SUCCEEDED(g_rae_aac.buffer(size, &buffer))) {
    BYTE* into = NULL;
    if (bytes && SUCCEEDED(IMFMediaBuffer_Lock(buffer, &into, NULL, NULL))) {
      memcpy(into, bytes, size);
      IMFMediaBuffer_Unlock(buffer);
      IMFMediaBuffer_SetCurrentLength(buffer, size);
    }
    IMFSample_AddBuffer(sample, buffer);
    IMFMediaBuffer_Release(buffer);
  }
  IMFSample_SetSampleTime(sample, 0);
  return sample;
}

/* The samples ready now after the first `frames` in `out`: the count then, or negative */
static int64_t rae_aac_take(RaeAacDecoder* decoder, float* out, int64_t frames, int64_t max_frames) {
  size_t frame_bytes = (size_t)decoder->channels * sizeof(float);
  for (;;) {
    MFT_OUTPUT_STREAM_INFO info = {0};
    IMFTransform_GetOutputStreamInfo(decoder->transform, 0, &info);
    DWORD room = (DWORD)(max_frames * (int64_t)frame_bytes);
    MFT_OUTPUT_DATA_BUFFER output = {0};
    output.pSample = rae_aac_sample(NULL, info.cbSize > room ? info.cbSize : room);
    if (!output.pSample) return -1;
    DWORD status = 0;
    HRESULT result = IMFTransform_ProcessOutput(decoder->transform, 0, 1, &output, &status);
    if (output.pEvents) IMFCollection_Release(output.pEvents);
    IMFMediaBuffer* buffer = NULL;
    if (SUCCEEDED(result) && SUCCEEDED(IMFSample_ConvertToContiguousBuffer(output.pSample, &buffer))) {
      BYTE* from = NULL;
      DWORD bytes = 0;
      if (SUCCEEDED(IMFMediaBuffer_Lock(buffer, &from, NULL, &bytes))) {
        int64_t got = (int64_t)(bytes / frame_bytes);
        if (got > max_frames - frames) got = max_frames - frames;
        memcpy(out + frames * decoder->channels, from, (size_t)got * frame_bytes);
        frames += got;
        IMFMediaBuffer_Unlock(buffer);
      }
      IMFMediaBuffer_Release(buffer);
    }
    IMFSample_Release(output.pSample);
    if (result == MF_E_TRANSFORM_NEED_MORE_INPUT) return frames;
    if (result == MF_E_TRANSFORM_STREAM_CHANGE) {
      if (!rae_aac_choose_output(decoder)) return -1;
    } else if (FAILED(result)) {
      return -1;
    }
  }
}

int64_t rae_audio_aac_decode(int64_t converter, uint8_t* packet, int64_t size, float* out,
                             int64_t max_frames, int64_t channels) {
  RaeAacDecoder* decoder = (RaeAacDecoder*)(intptr_t)converter;
  if (!decoder || channels != decoder->channels) return -1;
  if (size == 0) {
    IMFTransform_ProcessMessage(decoder->transform, MFT_MESSAGE_COMMAND_DRAIN, 0);
    return rae_aac_take(decoder, out, 0, max_frames);
  }
  IMFSample* sample = rae_aac_sample(packet, (DWORD)size);
  if (!sample) return -1;
  HRESULT given = IMFTransform_ProcessInput(decoder->transform, 0, sample, 0);
  IMFSample_Release(sample);
  return FAILED(given) ? -1 : rae_aac_take(decoder, out, 0, max_frames);
}

void rae_audio_aac_reset(int64_t converter) {
  RaeAacDecoder* decoder = (RaeAacDecoder*)(intptr_t)converter;
  if (decoder) IMFTransform_ProcessMessage(decoder->transform, MFT_MESSAGE_COMMAND_FLUSH, 0);
}

void rae_audio_aac_close(int64_t converter) {
  RaeAacDecoder* decoder = (RaeAacDecoder*)(intptr_t)converter;
  if (!decoder) return;
  IMFTransform_Release(decoder->transform);
  free(decoder);
}
