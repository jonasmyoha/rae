/* runtime_emoji_windows.c - one emoji cluster drawn by Windows for lib/Gpu2dEmoji: what the function
 * answers is in runtime_emoji.h. Included by rae_runtime.c.
 *
 * Platform reason: the emoji font (Segoe UI Emoji) and its layers, sequences and ligatures are the
 * system's, drawn by DirectWrite and Direct2D into a bitmap in memory. Both are loaded when first
 * needed, so a program links nothing new. */
#define COBJMACROS
#include <d2d1.h>
#include <dwrite.h>

static const IID rae_iid_d2d_factory = {0x06152247, 0x6f50, 0x465a, {0x92, 0x45, 0x11, 0x8b, 0xfd, 0x3b, 0x60, 0x07}};
static const IID rae_iid_dwrite_factory = {0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};

typedef HRESULT(WINAPI* RaeD2dCreate)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
typedef HRESULT(WINAPI* RaeDwriteCreate)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);

/* GDI's functions this file calls */
typedef struct {
  HDC(WINAPI* createDc)(HDC);
  HBITMAP(WINAPI* createBitmap)(HDC, const BITMAPINFO*, UINT, void**, HANDLE, DWORD);
  HGDIOBJ(WINAPI* select)(HDC, HGDIOBJ);
  BOOL(WINAPI* flush)(void);
  BOOL(WINAPI* deleteObject)(HGDIOBJ);
  BOOL(WINAPI* deleteDc)(HDC);
} RaeEmojiGdi;

static int rae_emoji_load_gdi(RaeEmojiGdi* gdi) {
  HMODULE library = LoadLibraryA("gdi32.dll");
  if (!library) return 0;
  gdi->createDc = (HDC(WINAPI*)(HDC))(void*)GetProcAddress(library, "CreateCompatibleDC");
  gdi->createBitmap = (HBITMAP(WINAPI*)(HDC, const BITMAPINFO*, UINT, void**, HANDLE, DWORD))(void*)GetProcAddress(library, "CreateDIBSection");
  gdi->select = (HGDIOBJ(WINAPI*)(HDC, HGDIOBJ))(void*)GetProcAddress(library, "SelectObject");
  gdi->flush = (BOOL(WINAPI*)(void))(void*)GetProcAddress(library, "GdiFlush");
  gdi->deleteObject = (BOOL(WINAPI*)(HGDIOBJ))(void*)GetProcAddress(library, "DeleteObject");
  gdi->deleteDc = (BOOL(WINAPI*)(HDC))(void*)GetProcAddress(library, "DeleteDC");
  return gdi->createDc && gdi->createBitmap && gdi->select && gdi->flush && gdi->deleteObject && gdi->deleteDc;
}

/* `layout` centered in the square that `target` draws into */
static int rae_emoji_draw(ID2D1DCRenderTarget* target, IDWriteTextLayout* layout, float side) {
  DWRITE_TEXT_METRICS size;
  if (FAILED(IDWriteTextLayout_GetMetrics(layout, &size))) return 0;
  ID2D1RenderTarget* base = (ID2D1RenderTarget*)target;
  D2D1_COLOR_F black = {0, 0, 0, 1}, clear = {0, 0, 0, 0};
  ID2D1SolidColorBrush* brush = NULL;
  if (FAILED(ID2D1RenderTarget_CreateSolidColorBrush(base, &black, NULL, &brush))) return 0;
  float widest = size.widthIncludingTrailingWhitespace > size.height ? size.widthIncludingTrailingWhitespace : size.height;
  float scale = widest > side ? side / widest : 1.0f;
  D2D1_MATRIX_3X2_F place = {0};
  place._11 = place._22 = scale;
  place._31 = (side - size.widthIncludingTrailingWhitespace * scale) / 2;
  place._32 = (side - size.height * scale) / 2;
  D2D1_POINT_2F origin = {0, 0};
  ID2D1RenderTarget_BeginDraw(base);
  ID2D1RenderTarget_Clear(base, &clear);
  ID2D1RenderTarget_SetTransform(base, &place);
  ID2D1RenderTarget_SetTextAntialiasMode(base, D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  ID2D1RenderTarget_DrawTextLayout(base, origin, layout, (ID2D1Brush*)brush,
                                   (D2D1_DRAW_TEXT_OPTIONS)4 /* ENABLE_COLOR_FONT */);
  int drawn = SUCCEEDED(ID2D1RenderTarget_EndDraw(base, NULL, NULL));
  ID2D1SolidColorBrush_Release(brush);
  return drawn;
}

int64_t rae_ext_Gpu2dEmoji_rasterize(rae_String text, int64_t pixels, uint8_t* out) {
  if (pixels <= 0 || pixels > 4096 || !out || !text.data || text.len <= 0) return 0;
  wchar_t wide[128];
  int length = MultiByteToWideChar(CP_UTF8, 0, (const char*)text.data, (int)text.len, wide, 128);
  if (length <= 0) return 0;
  HMODULE d2d = LoadLibraryA("d2d1.dll"), dwrite = LoadLibraryA("dwrite.dll");
  RaeD2dCreate createD2d = d2d ? (RaeD2dCreate)(void*)GetProcAddress(d2d, "D2D1CreateFactory") : NULL;
  RaeDwriteCreate createDwrite = dwrite ? (RaeDwriteCreate)(void*)GetProcAddress(dwrite, "DWriteCreateFactory") : NULL;
  RaeEmojiGdi gdi;
  if (!createD2d || !createDwrite || !rae_emoji_load_gdi(&gdi)) return 0;

  ID2D1Factory* factory = NULL;
  IDWriteFactory* writer = NULL;
  IDWriteTextFormat* format = NULL;
  IDWriteTextLayout* layout = NULL;
  ID2D1DCRenderTarget* target = NULL;
  BITMAPINFO info = {.bmiHeader = {sizeof(BITMAPINFOHEADER), (LONG)pixels, -(LONG)pixels, 1, 32, BI_RGB, 0, 0, 0, 0, 0}};
  uint8_t* bits = NULL;
  HDC screen = gdi.createDc(NULL);
  HBITMAP bitmap = gdi.createBitmap(screen, &info, DIB_RGB_COLORS, (void**)&bits, NULL, 0);
  HGDIOBJ before = bitmap ? gdi.select(screen, bitmap) : NULL;
  D2D1_RENDER_TARGET_PROPERTIES kind = {
      D2D1_RENDER_TARGET_TYPE_SOFTWARE, {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}, 96, 96,
      D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT};
  RECT whole = {0, 0, (LONG)pixels, (LONG)pixels};
  float side = (float)pixels;
  /* the font's line is 1.33 em high: this size fills the square */
  int drawn = bitmap && bits &&
      SUCCEEDED(createD2d(D2D1_FACTORY_TYPE_SINGLE_THREADED, &rae_iid_d2d_factory, NULL, (void**)&factory)) &&
      SUCCEEDED(createDwrite(DWRITE_FACTORY_TYPE_SHARED, &rae_iid_dwrite_factory, (IUnknown**)&writer)) &&
      SUCCEEDED(IDWriteFactory_CreateTextFormat(writer, L"Segoe UI Emoji", NULL, DWRITE_FONT_WEIGHT_NORMAL,
                                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, side * 0.75f,
                                                L"en-us", &format)) &&
      SUCCEEDED(IDWriteFactory_CreateTextLayout(writer, wide, (UINT32)length, format, side * 16, side * 4, &layout)) &&
      SUCCEEDED(ID2D1Factory_CreateDCRenderTarget(factory, &kind, &target)) &&
      SUCCEEDED(ID2D1DCRenderTarget_BindDC(target, screen, &whole)) && rae_emoji_draw(target, layout, side);
  if (target) ID2D1DCRenderTarget_Release(target);
  if (layout) IDWriteTextLayout_Release(layout);
  if (format) IDWriteTextFormat_Release(format);
  if (writer) IDWriteFactory_Release(writer);
  if (factory) ID2D1Factory_Release(factory);
  gdi.flush();
  int64_t shown = 0;
  for (int64_t at = 0; drawn && at < pixels * pixels * 4; at += 4) {
    out[at] = bits[at + 2];
    out[at + 1] = bits[at + 1];
    out[at + 2] = bits[at];
    out[at + 3] = bits[at + 3];
    if (bits[at + 3]) shown = 1;
  }
  if (before) gdi.select(screen, before);
  if (bitmap) gdi.deleteObject(bitmap);
  gdi.deleteDc(screen);
  return shown;
}
