/* The MSDF atlas registry (SdfText.loadAtlas) and the CPU glyph compositing, split from
 * runtime_image_sdl3.c: included there (SDL3 builds) and by a hosted guest's runtime
 * (runtime_hosted_gpu2d.c, docs/hosted-target.md), which loads its fonts without SDL3. */

/* ---- MTSDF text compositing into the packed-0xRRGGBB framebuffer (see
 * lib/sdf_text.rae). Rae parses the atlas JSON + lays out glyphs; here we hold
 * the raw RGBA atlas and composite one glyph quad at a time: bilinear-sample
 * the field, median(r,g,b), screenPxRange smoothstep -> coverage, alpha-blend
 * the text color over the framebuffer. This is the SDL3 (CPU-framebuffer) port
 * of the raylib MSDF shader — no GPU shader needed. ---- */
/* The atlas table grows (it is never full) and is keyed by path: loading a
 * path that is already loaded at the same size returns its handle, so a
 * program that mounts a scene, or alternates two themes, many times keeps a
 * fixed number of atlases instead of running out (#98525791: an 8-slot table
 * that silently answered 0 when full made every Text and icon vanish). Handles
 * are 1-based and stay valid for the life of the program, and an atlas's
 * pixels are never moved or freed. The lock covers the table itself: a font
 * may be loaded on a task while the UI thread reads another atlas. */
static pthread_mutex_t g_sdf_atlas_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned char** g_sdf_atlas = NULL;
static int* g_sdf_atlas_w = NULL;
static int* g_sdf_atlas_h = NULL;
static char** g_sdf_atlas_path = NULL;
static int g_sdf_atlas_n = 0;
static int g_sdf_atlas_cap = 0;

static int rae_sdf_atlas_reserve(void) {
    if (g_sdf_atlas_n < g_sdf_atlas_cap) return 1;
    int cap = g_sdf_atlas_cap > 0 ? g_sdf_atlas_cap * 2 : 8;
    unsigned char** px = (unsigned char**)realloc(g_sdf_atlas, (size_t)cap * sizeof *px);
    if (px) g_sdf_atlas = px;
    int* ws = (int*)realloc(g_sdf_atlas_w, (size_t)cap * sizeof *ws);
    if (ws) g_sdf_atlas_w = ws;
    int* hs = (int*)realloc(g_sdf_atlas_h, (size_t)cap * sizeof *hs);
    if (hs) g_sdf_atlas_h = hs;
    char** paths = (char**)realloc(g_sdf_atlas_path, (size_t)cap * sizeof *paths);
    if (paths) g_sdf_atlas_path = paths;
    if (!px || !ws || !hs || !paths) return 0;
    g_sdf_atlas_cap = cap;
    return 1;
}

/* The number of atlas handles handed out (handles are 1..count). */
static int64_t rae_sdf_atlas_count(void) {
    pthread_mutex_lock(&g_sdf_atlas_lock);
    int64_t count = (int64_t)g_sdf_atlas_n;
    pthread_mutex_unlock(&g_sdf_atlas_lock);
    return count;
}

/* Atlas `handle`'s pixels and size; 0 (and NULL / 0 / 0) when there is none. */
static int rae_sdf_atlas_get(int64_t handle, const unsigned char** px, int* w, int* h) {
    pthread_mutex_lock(&g_sdf_atlas_lock);
    int ok = handle >= 1 && handle <= g_sdf_atlas_n && g_sdf_atlas[handle - 1] != NULL;
    *px = ok ? g_sdf_atlas[handle - 1] : NULL;
    *w = ok ? g_sdf_atlas_w[handle - 1] : 0;
    *h = ok ? g_sdf_atlas_h[handle - 1] : 0;
    pthread_mutex_unlock(&g_sdf_atlas_lock);
    return ok;
}

/* The handle already loaded from `path` at w x h, or 0. Caller holds the lock. */
static int64_t rae_sdf_atlas_find_locked(const char* path, int64_t w, int64_t h) {
    for (int i = 0; i < g_sdf_atlas_n; i++) {
        if (g_sdf_atlas_w[i] == (int)w && g_sdf_atlas_h[i] == (int)h
            && strcmp(g_sdf_atlas_path[i], path) == 0) return i + 1;
    }
    return 0;
}

int64_t rae_ext_SdfText_loadAtlas(rae_String path, int64_t w, int64_t h) {
    if (!path.data || w <= 0 || h <= 0) {
        fprintf(stderr, "[sdf] error: atlas %s has no size (%lldx%lld) in its JSON sidecar\n",
                path.data ? (const char*)path.data : "(none)", (long long)w, (long long)h);
        return 0;
    }
    pthread_mutex_lock(&g_sdf_atlas_lock);
    int64_t loaded = rae_sdf_atlas_find_locked((const char*)path.data, w, h);
    pthread_mutex_unlock(&g_sdf_atlas_lock);
    if (loaded) return loaded;
    FILE* f = fopen(RAE_GUEST_PATH(path.data), "rb");
    if (!f) { fprintf(stderr, "[sdf] cannot open %s\n", (const char*)path.data); return 0; }
    size_t bytes = (size_t)w * (size_t)h * 4;
    unsigned char magic[4] = {0};
    size_t magic_n = fread(magic, 1, 4, f);
    unsigned char* px = NULL;
    if (magic_n == 4 && magic[0] == 0x89 && magic[1] == 0x50 && magic[2] == 0x4E && magic[3] == 0x47) {
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);
        unsigned char* file_bytes = len > 0 ? (unsigned char*)malloc((size_t)len) : NULL;
        if (!file_bytes || fread(file_bytes, 1, (size_t)len, f) != (size_t)len) {
            free(file_bytes); fclose(f);
            fprintf(stderr, "[sdf] short read on %s\n", (const char*)path.data); return 0;
        }
        fclose(f);
        unsigned pw = 0, ph = 0;
        unsigned err = lodepng_decode32(&px, &pw, &ph, file_bytes, (size_t)len);
        free(file_bytes);
        if (err) { fprintf(stderr, "[sdf] %s: %s\n", (const char*)path.data, lodepng_error_text(err)); return 0; }
        if ((int64_t)pw != w || (int64_t)ph != h) {
            free(px);
            fprintf(stderr, "[sdf] %s is %ux%u but its JSON sidecar says %lldx%lld\n",
                    (const char*)path.data, pw, ph, (long long)w, (long long)h);
            return 0;
        }
    } else {
        fseek(f, 0, SEEK_SET);
        px = (unsigned char*)malloc(bytes);
        if (!px) { fclose(f); return 0; }
        size_t got = fread(px, 1, bytes, f);
        fclose(f);
        if (got != bytes) { free(px); fprintf(stderr, "[sdf] short read on %s\n", (const char*)path.data); return 0; }
    }
    pthread_mutex_lock(&g_sdf_atlas_lock);
    /* Another thread may have loaded the same path while this one read it. */
    loaded = rae_sdf_atlas_find_locked((const char*)path.data, w, h);
    if (loaded) { pthread_mutex_unlock(&g_sdf_atlas_lock); free(px); return loaded; }
    char* key = strdup((const char*)path.data);
    if (!key || !rae_sdf_atlas_reserve()) {
        pthread_mutex_unlock(&g_sdf_atlas_lock);
        free(key); free(px);
        fprintf(stderr, "[sdf] error: out of memory for atlas %s\n", (const char*)path.data);
        return 0;
    }
    g_sdf_atlas[g_sdf_atlas_n] = px; g_sdf_atlas_w[g_sdf_atlas_n] = (int)w; g_sdf_atlas_h[g_sdf_atlas_n] = (int)h;
    g_sdf_atlas_path[g_sdf_atlas_n] = key;
    int64_t handle = ++g_sdf_atlas_n;  /* 1-based */
    pthread_mutex_unlock(&g_sdf_atlas_lock);
    return handle;
}

static float rae_sdf_median(float a, float b, float c) {
    return fmaxf(fminf(a, b), fminf(fmaxf(a, b), c));
}

/* sx0..sy1: dest rect in framebuffer pixels (sy0 top, sy1 bottom). au0..av1:
 * source rect in atlas pixels, top-left origin. */
void rae_ext_SdfText_blitGlyph(int64_t* fb, int64_t fbW, int64_t fbH, int64_t atlas,
                          float sx0, float sy0, float sx1, float sy1,
                          float au0, float av0, float au1, float av1,
                          float screenPxRange, int64_t rgb){
    const unsigned char* ap = NULL;
    int aw = 0, ah = 0;
    if (!fb || !rae_sdf_atlas_get(atlas, &ap, &aw, &ah)) return;
    float tr = (float)((rgb >> 16) & 0xFF), tg = (float)((rgb >> 8) & 0xFF), tb = (float)(rgb & 0xFF);
    int x0 = (int)floor(sx0), x1 = (int)ceil(sx1);
    int y0 = (int)floor(sy0), y1 = (int)ceil(sy1);
    double sw = sx1 - sx0, sh = sy1 - sy0;
    if (sw <= 0 || sh <= 0) return;
    for (int py = y0; py < y1; py++) {
        if (py < 0 || py >= fbH) continue;
        for (int px = x0; px < x1; px++) {
            if (px < 0 || px >= fbW) continue;
            double fx = ((double)px + 0.5 - sx0) / sw;
            double fy = ((double)py + 0.5 - sy0) / sh;
            /* atlas sample point (texel-center bilinear) */
            double gx = au0 + fx * (au1 - au0) - 0.5;
            double gy = av0 + fy * (av1 - av0) - 0.5;
            int ix = (int)floor(gx), iy = (int)floor(gy);
            double tx = gx - ix, ty = gy - iy;
            float chan[3] = {0, 0, 0};
            for (int ch = 0; ch < 3; ch++) {
                float s00, s10, s01, s11;
                #define RAE_SDF_TX(xx, yy) (ap[(((yy) < 0 ? 0 : (yy) >= ah ? ah - 1 : (yy)) * aw + ((xx) < 0 ? 0 : (xx) >= aw ? aw - 1 : (xx))) * 4 + ch] / 255.0f)
                s00 = RAE_SDF_TX(ix, iy);     s10 = RAE_SDF_TX(ix + 1, iy);
                s01 = RAE_SDF_TX(ix, iy + 1); s11 = RAE_SDF_TX(ix + 1, iy + 1);
                #undef RAE_SDF_TX
                float top = s00 + (s10 - s00) * (float)tx;
                float bot = s01 + (s11 - s01) * (float)tx;
                chan[ch] = top + (bot - top) * (float)ty;
            }
            float sd = rae_sdf_median(chan[0], chan[1], chan[2]);
            float cov = (sd - 0.5f) * (float)screenPxRange + 0.5f;
            if (cov <= 0.0f) continue;
            if (cov > 1.0f) cov = 1.0f;
            int64_t bg = fb[py * fbW + px];
            float br = (float)((bg >> 16) & 0xFF), bgc = (float)((bg >> 8) & 0xFF), bb = (float)(bg & 0xFF);
            int rr = (int)(tr * cov + br * (1.0f - cov) + 0.5f);
            int gg = (int)(tg * cov + bgc * (1.0f - cov) + 0.5f);
            int bbv = (int)(tb * cov + bb * (1.0f - cov) + 0.5f);
            fb[py * fbW + px] = (int64_t)((rr << 16) | (gg << 8) | bbv);
        }
    }
}

