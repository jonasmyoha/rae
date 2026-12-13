/* A hosted guest's frame block and answer (docs/hosted-target.md), shared by runtime_hosted.c
 * (the guest ABI) and runtime_hosted_gpu2d.c (Gpu2d's window and input from the block). Fixed
 * layouts, little-endian, versioned: a field is only ever added at the end, and a guest reads the
 * fields of a later version only when the host wrote that version. */
#ifndef RAE_RUNTIME_HOSTED_H
#define RAE_RUNTIME_HOSTED_H

#define RAE_HOSTED_TOUCHES 10
#define RAE_HOSTED_KEY_BYTES 64     /* 512 keys, by SDL scancode */
#define RAE_HOSTED_TEXT_BYTES 256

typedef struct RaeHostedTouch {
  int32_t id;                /* stable while the finger is down */
  float x;                   /* design units */
  float y;
  int32_t pressed;           /* 1 in the frame it went down */
} RaeHostedTouch;

/* The frame block. Version 1: 64 bytes; version 2: 744 bytes */
typedef struct RaeHostedFrameIn {
  int32_t version;           /*   0: the block's version the host wrote */
  int32_t frame;             /*   4: the host's count of this guest's frames, 0 in guestCreate */
  double wallMs;             /*   8: the wall clock, ms since 1970 (a self-test's test clock) */
  double seconds;            /*  16: a monotonic clock, seconds */
  float width;               /*  24: the surface, in its design units */
  float height;              /*  28 */
  float scale;               /*  32: design units to pixels */
  float safeTop;             /*  36: the safe area's insets, design units */
  float safeRight;           /*  40 */
  float safeBottom;          /*  44 */
  float safeLeft;            /*  48 */
  float keyboardHeight;      /*  52: the on-screen keyboard over the surface's bottom */
  int32_t shown;             /*  56: 1 when the surface is on screen */
  int32_t woke;              /*  60: 1 when this frame is the wake the guest asked for */
  /* version 2: input, in the surface's design units */
  float pointerX;            /*  64 */
  float pointerY;            /*  68 */
  int32_t pointerDown;       /*  72: a button or a finger is down */
  int32_t pointerPressed;    /*  76: it went down this frame */
  int32_t pointerReleased;   /*  80: it came up this frame */
  int32_t pointerKind;       /*  84: Gpu2d.pointerKind's codes (0 mouse, 1 touch, 2 pen) */
  int32_t buttonsDown;       /*  88: bit b for mouse button b (1 left, 2 middle, 3 right) */
  int32_t buttonsPressed;    /*  92 */
  int32_t buttonsReleased;   /*  96 */
  int32_t clicks;            /* 100: the press's click count (2 a double click) */
  float wheelX;              /* 104 */
  float wheelY;              /* 108 */
  int32_t wheelKind;         /* 112: Gpu2d.wheelKind's codes */
  float pinchScale;          /* 116: 1 for none */
  int32_t focused;           /* 120: the surface has the keyboard's focus */
  int32_t touchCount;        /* 124: at most RAE_HOSTED_TOUCHES */
  RaeHostedTouch touches[RAE_HOSTED_TOUCHES];          /* 128 */
  uint8_t keysDown[RAE_HOSTED_KEY_BYTES];              /* 288: bit k for SDL scancode k */
  uint8_t keysPressed[RAE_HOSTED_KEY_BYTES];           /* 352 */
  uint8_t keysRepeated[RAE_HOSTED_KEY_BYTES];          /* 416 */
  int32_t textLength;        /* 480: typed text this frame, UTF-8 */
  uint8_t text[RAE_HOSTED_TEXT_BYTES];                 /* 484 */
  int32_t padding;           /* 740 */
} RaeHostedFrameIn;

/* The answer. Version 1: 16 bytes; version 2: 88 bytes; version 3: 96 bytes. Addresses are in the
 * guest's memory;
 * a render list's batches and items are 8-byte Ints, its floats and clips 4-byte floats */
typedef struct RaeHostedFrameOut {
  int32_t version;           /*  0 */
  int32_t wantsFrame;        /*  4: 1: run the next frame as soon as the host can */
  double wakeAtMs;           /*  8: the wall clock time to be run again at, 0 for none */
  /* version 2: what Gpu2d drew (docs/gpu2d-render-list.md) */
  int32_t listVersion;       /* 16: the render list's format version; 0: nothing drawn yet */
  int32_t listDrawn;         /* 20: 1: this frame drew a new list; 0: the last one stands */
  float listWidth;           /* 24: the surface the list was drawn for */
  float listHeight;          /* 28 */
  int32_t batches;           /* 32: address */
  int32_t batchInts;         /* 36: count */
  int32_t items;             /* 40 */
  int32_t itemInts;          /* 44 */
  int32_t floats;            /* 48 */
  int32_t floatCount;        /* 52 */
  int32_t clips;             /* 56 */
  int32_t clipFloats;        /* 60 */
  int32_t dropped;           /* 64: draws the list could not carry */
  int32_t atlases;           /* 68: address of the font atlas table (RaeHostedAtlas each) */
  int32_t atlasCount;        /* 72 */
  int32_t images;            /* 76: address of the image table (RaeHostedImage each) */
  int32_t imageCount;        /* 80 */
  int32_t padding;           /* 84 */
  /* version 3: the messages the guest sent this frame (lib/hosted/Messages: records of a kind, a
   * length and its bytes), its sounds and its network requests among them */
  int32_t outbox;            /* 88: address */
  int32_t outboxLength;      /* 92: bytes */
} RaeHostedFrameOut;

/* A font atlas the guest loaded (SdfText.loadAtlas): its handle is its index + 1, as a list's
 * text batches name it */
typedef struct RaeHostedAtlas {
  int32_t path;              /* address of its file's path, UTF-8 */
  int32_t pathLength;
  int32_t width;
  int32_t height;
  int32_t pixels;            /* address of its RGBA8 pixels */
} RaeHostedAtlas;

/* An image the guest's canvas holds: a list's image items name its handle */
typedef struct RaeHostedImage {
  int32_t handle;
  int32_t width;
  int32_t height;
  int32_t pixels;            /* address of its RGBA8 pixels, width x 4 bytes a row */
} RaeHostedImage;

extern RaeHostedFrameIn rae_hosted_in;
extern RaeHostedFrameOut rae_hosted_out;

#endif
