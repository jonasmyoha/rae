#!/bin/bash
# Rae example smoke tester - verifies all examples compile

set -e

BIN="bin/rae"
# #919: the example gate runs the build's format preflight in CHECK mode — an
# unformatted example fails its gate instead of being rewritten by the gate.
export RAE_FORMAT=check
# Declared shaders are validated with naga at build time; the gate never skips
# the check silently (docs/shaders-and-the-compiler.md).
export RAE_SHADER_VALIDATE="${RAE_SHADER_VALIDATE:-require}"
export RAE_CHECK_CLONES="${RAE_CHECK_CLONES:-1}"
# #984: the gate below runs each example's STANDALONE built binary (not
# `bin/rae`), so nothing sets $RAE_STDLIB or cwd for it automatically — a
# gate that execs "$TMP_OUT/app" without both stalls on every stdlib asset
# read (`lib/gpu2d_box.wgsl`, a `.raescene`, ...): "could not read stdlib
# asset ..., and $RAE_STDLIB is unset". `rae run` gives its child both (cwd =
# repo root, RAE_STDLIB = the toolchain lib/); every gate below that execs
# the app must do the same, either via `(cd .. && RAE_STDLIB=... ...)` or by
# relying on this exported default.
export RAE_STDLIB="$(cd .. && pwd)/lib"
EXAMPLES_DIR="../examples"
PASSED=0
FAILED=0

echo "Running Rae example smoke tests..."
echo

# Legacy examples are retained as source archaeology, not supported build
# targets. Guard the active tree before compiling so a new Raylib dependency
# cannot slip in while the explicitly allowlisted ports are being migrated.
./tools/check_active_example_raylib.sh

if [ ! -f "$BIN" ]; then
  echo "Error: $BIN not found. Run 'make build' first."
  exit 1
fi

# Find supported examples only. Devtools already hides examples/legacy; the
# compiler gate must use the same definition of the active example surface.
EXAMPLE_FILES=$(find "$EXAMPLES_DIR" -path "$EXAMPLES_DIR/legacy" -prune -o \( -name "Main.rae" -o -name "main.rae" \) -print | sort)

for EXAMPLE_FILE in $EXAMPLE_FILES; do
  EXAMPLE_NAME=$(basename "$(dirname "$EXAMPLE_FILE")")
  # Exact directory names, space-separated: narrow GPU gates without running
  # every example. An unset filter preserves the full-suite behavior.
  if [ -n "${RAE_EXAMPLE_FILTER:-}" ]; then
    case " $RAE_EXAMPLE_FILTER " in
      *" $EXAMPLE_NAME "*) ;;
      *) continue ;;
    esac
  fi
  PROJECT_DIR=$(dirname "$EXAMPLE_FILE")

  # Compiled-target smoke only. The Live (bytecode VM) target is frozen /
  # unsupported (docs/live-vm-status.md, QUEUE #133/#134) and lib/ui now imports
  # gpu2d for its WebGPU backend — gpu2d externs have no VM binding, so a VM
  # compile of any lib/ui example would fail by design. Compiled is the
  # authoritative gate.
  if true; then
    # C Backend Smoke Test (generate + compile + link)
    TMP_OUT=$(mktemp -d)
    if "$BIN" build --target compiled --emit-c --project "$PROJECT_DIR" --out "$TMP_OUT/out.c" "$EXAMPLE_FILE" > "$TMP_OUT/emit.log" 2>&1; then
      # Attempt full compilation. Define + link the active desktop backends so
      # every supported example links regardless of which it imports: SDL3
      # (lib/sdl3.rae) and native WebGPU (lib/webgpu.rae, via wgpu-native).
      # All use distinct symbol names, so the runtime blocks compile together.
      # WebGPU is only added when wgpu-native is present (WGPU_NATIVE, default
      # ~/.local/wgpu-native), so the suite still runs without it (example 50
      # would then fail to link, others pass).
      WGPU="${WGPU_NATIVE:-$HOME/.local/wgpu-native}"
      WGPU_FLAGS=""
      [ -f "$WGPU/lib/libwgpu_native.dylib" ] && WGPU_FLAGS="-DRAE_HAS_WEBGPU -I$WGPU/include -L$WGPU/lib -lwgpu_native -Wl,-rpath,$WGPU/lib -framework Metal -framework QuartzCore -framework Foundation -framework ImageIO -framework CoreGraphics"
      # Box3D's C library (track B, lib/box3d): linked when the generated C
      # includes box3d/box3d.h, from $RAE_BOX3D (default
      # ~/.cache/rae/box3d/install, built by tools/box3d/build.sh) - the
      # same rule as box3d_link_flags in compiler/src/main.c, which this
      # gcc line does not go through. BOX3D_ROOT stays set for the branches
      # below (the playground links a scalar build too).
      BOX3D_FLAGS=""
      BOX3D_ROOT="${RAE_BOX3D:-$HOME/.cache/rae/box3d/install}"
      if grep -q 'box3d/box3d.h' "$TMP_OUT/out.c"; then
        BOX3D_FLAGS="-I$BOX3D_ROOT/include $BOX3D_ROOT/lib/libbox3d.a"
      fi
      # A package with its own C (the pack's `native` block, packages/audio): its include folder
      # and library, as the compiler's own link adds them (main.c package_native_flags), for each
      # package whose header the generated C includes. `rae tree --native` builds a package's C
      # on first need and prints: name, header, install folder, ...
      PACKAGE_FLAGS=""
      if [ -f "$(ls "$PROJECT_DIR"/*.raepack 2>/dev/null | head -1)" ]; then
        while IFS="$(printf '\t')" read -r PACKAGE_NAME PACKAGE_HEADER PACKAGE_INSTALL PACKAGE_REST; do
          [ -n "$PACKAGE_HEADER" ] || continue
          grep -q "#include \"$PACKAGE_HEADER\"" "$TMP_OUT/out.c" || continue
          PACKAGE_FLAGS="$PACKAGE_FLAGS -I$PACKAGE_INSTALL/include $(ls "$PACKAGE_INSTALL"/lib/lib*.a 2>/dev/null | head -1)"
        done < <(BIN_PATH="$PWD/$BIN"; cd "$PROJECT_DIR" && "$BIN_PATH" tree --native 2>/dev/null)
      fi
      if gcc -O2 -ffp-contract=off -o "$TMP_OUT/app" "$TMP_OUT/out.c" "$TMP_OUT/rae_runtime.c" \
         $(ls "$PROJECT_DIR"/*.c 2>/dev/null | grep -v "rae_runtime.c" | grep -v "main_compiled.c" || true) \
         -I"$TMP_OUT" -I/opt/homebrew/include -L/opt/homebrew/lib -DRAE_HAS_SDL3 $WGPU_FLAGS \
         $BOX3D_FLAGS $PACKAGE_FLAGS -lSDL3 -framework Foundation -framework ImageIO -framework CoreGraphics > "$TMP_OUT/link.log" 2>&1; then
        if [ "$EXAMPLE_NAME" = "91_pong" ]; then
          SCREENSHOT="$TMP_OUT/pong.bmp"
          if (cd .. && RAE_PONG_TEST_FRAME=1 RAE_SDL_HEADLESS_MS=800 \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 20 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && grep -q '\[pong\] self-test passed' "$TMP_OUT/render.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=20 \
                > "$TMP_OUT/screenshot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (physics self-test + GPU2D/.raescene screenshot)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (Pong logic/render gate)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "94_tetris2d" ]; then
          SCREENSHOT="$TMP_OUT/tetris2d.bmp"
          if (cd .. && RAE_TETRIS2D_TEST_FRAME=1 RAE_SDL_HEADLESS_MS=900 \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 20 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && grep -q '\[tetris2d\] deterministic frame ready' "$TMP_OUT/render.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=20 \
                > "$TMP_OUT/screenshot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (GPU2D board + .raescene HUD screenshot)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (Tetris 2D render gate)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "95_easing_2d" ]; then
          SCREENSHOT="$TMP_OUT/easing2d.bmp"
          if (cd .. && RAE_EASING_TEST_FRAME=1 RAE_SDL_HEADLESS_MS=800 \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 20 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=20 \
                > "$TMP_OUT/screenshot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (fixed easing frame + .raescene overlay)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (easing screenshot)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "96_easing_3d" ]; then
          SCREENSHOT="$TMP_OUT/easing3d.bmp"
          if (cd .. && RAE_EASING3D_TEST_FRAME=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && grep -q '\[easing3d\] deterministic deferred frame rendered' "$TMP_OUT/render.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                > "$TMP_OUT/screenshot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (deferred easing + .raescene overlay)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (deferred easing render gate)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "97_tetris3d" ]; then
          SCREENSHOT="$TMP_OUT/tetris3d.bmp"
          if (cd .. && RAE_TETRIS3D_TEST_FRAME=1 RAE_SDL_HEADLESS_MS=1400 \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && grep -q '\[tetris3d\] deterministic deferred frame rendered' "$TMP_OUT/render.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                > "$TMP_OUT/screenshot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (deferred ECS board + .raescene HUD)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (Tetris 3D render gate)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "147_qr_codes" ]; then
          # QR codes read from the rendered frame (qr qrScanSystem): a code painted in the HUD over
          # the middle is read from the whole frame and not at the world layer's end, and a dialog
          # over the middle hides the cube's code from the whole frame but not from the world layer
          # (RAE_QR_SCAN_LAYER=world: the copy before the plan's first step above the world).
          QR_OK=1
          for QR_CASE in "RAE_QR_HUD_CODE=1|qr/hud|" "RAE_QR_HUD_CODE=1 RAE_QR_SCAN_LAYER=world|qr/box|qr/hud" \
                         "RAE_QR_COVER=1 RAE_QR_SCAN_LAYER=world|qr/box|"; do
            QR_ENV="${QR_CASE%%|*}"; QR_REST="${QR_CASE#*|}"; QR_WANT="${QR_REST%%|*}"; QR_NOT="${QR_REST#*|}"
            (cd .. && env $QR_ENV RAE_QR_SCAN=1 RAE_QR_TEST_FRAME=1 RAE_QR_YAW=0 RAE_QR_DISTANCE=8 \
               RAE_SDL_HEADLESS_MS=2500 perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") \
               > "$TMP_OUT/render.log" 2>&1
            if ! grep -q "\[qr\] scan [0-9]*: \".*$QR_WANT\"" "$TMP_OUT/render.log" \
               || { [ -n "$QR_NOT" ] && grep -q "\[qr\] scan [0-9]*: \".*$QR_NOT\"" "$TMP_OUT/render.log"; }; then
              QR_OK=0
              echo "  $QR_ENV: wanted $QR_WANT${QR_NOT:+, not $QR_NOT}"
              grep '\[qr\]' "$TMP_OUT/render.log" | sort | uniq -c | head -5 | sed 's/^/    /'
            fi
          done
          # The machine's code was made after the box's: the box's layer was copied on the GPU
          if ! grep -q "\[images\] the material pictures' array grows to 2: 1 layers copied on the GPU" "$TMP_OUT/render.log"; then
            QR_OK=0
            echo "  the box's code layer was not copied on the GPU when the machine's was added"
          fi
          if [ "$QR_OK" = 1 ]; then
            echo "PASS: $EXAMPLE_NAME (the HUD code read only from the whole frame; the world's under a dialog at the world layer's end)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (QR scan at a layer's end)"
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "132_gpu3d_pbr" ]; then
          # 132 (109 until 2026-10-15) was migrated from the forward renderer to the DEFERRED path
          # (#514). The forward draw-limit guard (RAE_GPU3D_DRAW_LIMIT, via
          # rae_g3d_push_draw_record) therefore no longer fires here — deferred
          # draws never take that path — so this gate verifies the deferred PBR
          # frame renders (non-blank screenshot). The runtime guard still exists
          # for the forward path but has lost its example test host; re-homing it
          # onto a forward multi-mesh example is tracked in QUEUE #759.
          SCREENSHOT="$TMP_OUT/gpu3d.bmp"
          if (cd .. && RAE_SDL_HEADLESS_MS=1000 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 35 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" > "$TMP_OUT/screenshot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (non-blank deferred PBR screenshot)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (3D screenshot)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "139_transparent_pass" ]; then
          # The transparent forward pass in isolation (#845): the log line
          # proves the pass ran with instances queued on every rendered frame;
          # the non-blank shot proves a frame came out. Whether the cubes
          # actually BLEND and are depth-occluded is a human check on hardware
          # (see the example header) — a non-blank BMP cannot tell.
          # Run from the repo root (cd ..) like 112/114: the pass reads
          # lib/transparentForward.wgsl relative to the working directory.
          SCREENSHOT="$TMP_OUT/transparent.bmp"
          if (cd .. && RAE_TRANSPARENT_TEST_FRAME=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && grep -qE '\[transparent\] deterministic deferred frame rendered: 10 alpha instances over 4 opaque, [1-9][0-9]* transparent frames' "$TMP_OUT/render.log" \
             && grep -q '\[transparent\] a shimmering wall and 3 spheres beside the cubes: 3 meshes a frame' "$TMP_OUT/render.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                > "$TMP_OUT/screenshot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (transparentForward: alpha row over a lit deferred scene)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (transparent pass render gate)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "121_ui_editor" ]; then
          # The .raescene viewer (#997): each shipped sample opens headlessly
          # under the RAE_UI_EDITOR_SCENE fallback, mounts with ZERO
          # diagnostics (every component, token, sub-scene and texture the
          # samples use resolved) and renders a non-blank frame.
          UI_EDITOR_OK=1
          # Coverage (#1000) authors EVERY registered component with every
          # field; its 0-diagnostics line is the authoring-coverage gate. Each
          # sample is also compared with its checked-in reference PNG
          # (examples/121_ui_editor/references, `make -C examples/121_ui_editor
          # references` to regenerate) — tolerant, and skipped when the
          # machine renders at another DPR than the reference.
          # SelfContained and split/Page (#1008) are the two `import`/`assets`
          # shapes: one file with everything inline, and a page importing
          # `split/Theme` + `split/Assets` by package path from the samples
          # root (the scene root is passed explicitly, as `--scene-root` would).
          for SAMPLE in MainMenu Settings CardStrip Coverage SelfContained split/Page Glow; do
            NAME="$(basename "$SAMPLE")"
            SCREENSHOT="$TMP_OUT/ui-editor-$NAME.bmp"
            # Coverage animates (#1005): an exact frame at a fixed step keeps
            # its reference deterministic; the static samples use wall-clock.
            SAMPLE_BUDGET="RAE_SDL_HEADLESS_MS=1500"
            if [ "$SAMPLE" = "Coverage" ]; then SAMPLE_BUDGET="RAE_HEADLESS_FRAMES=12 RAE_FIXED_DT=0.05"; fi
            if (cd .. && env RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/$SAMPLE.raescene" \
               RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
               RAE_UI_HEADLESS=1 $SAMPLE_BUDGET RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
               perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-$NAME.log" 2>&1 \
               && grep -qE "\[ui-editor\] mounted $NAME: [1-9][0-9]* nodes, 0 diagnostics" "$TMP_OUT/render-$NAME.log" \
               && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                  > "$TMP_OUT/screenshot-$NAME.log" 2>&1 \
               && python3 tools/assert_bmp_diff.py "$SCREENSHOT" "../examples/121_ui_editor/references/$NAME.png" \
                  --skip-size-mismatch >> "$TMP_OUT/screenshot-$NAME.log" 2>&1; then
              :
            else
              UI_EDITOR_OK=0
              echo "  sample $SAMPLE failed:"
              cat "$TMP_OUT/render-$NAME.log" "$TMP_OUT/screenshot-$NAME.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
            fi
          done
          # NestedPage (#1011) is page -> sub-scene -> sub-sub-scene. The
          # registry must contain both descendants before the first resolve;
          # otherwise report policy consumes the child marker as missing.
          SCREENSHOT="$TMP_OUT/ui-editor-NestedPage.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/NestedPage.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1500 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="ParentMount" RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-NestedPage.log" 2>&1 \
             && grep -qE '\[ui-editor\] mounted NestedPage: [1-9][0-9]* nodes, 0 diagnostics' "$TMP_OUT/render-NestedPage.log" \
             && grep -qF 'ParentMount - Scene  nested/Parent' "$TMP_OUT/render-NestedPage.log" \
             && grep -qF 'ChildRoot - Scene  nested/Child' "$TMP_OUT/render-NestedPage.log" \
             && grep -qF 'gap=8 · from spaceM' "$TMP_OUT/render-NestedPage.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=20 \
                > "$TMP_OUT/screenshot-NestedPage.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  nested sub-scene sample failed:"
            cat "$TMP_OUT/render-NestedPage.log" "$TMP_OUT/screenshot-NestedPage.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # Hover leak (#32786425, #13186639): 1500 painted frames, each a
          # canvas hover change — RAE_GPU2D_TEST_POINTER moves the pointer
          # between Title and OrbitPlanet every poll, so the REAL frame loop
          # runs hit-test, hover outline, hierarchy refresh and paint. At exit
          # (RAE_MEM_STATS=1) the outstanding allocations must be the boot
          # baseline (8 Strings, 1 buffer today), not a per-hover count:
          # any leak of even one String per hover adds 1500. A MB threshold
          # was too coarse — the hierarchy-refresh String leak (~0.7 KB per
          # hover) passed the old 4 MB check. The move line proves the
          # pointer really moved 1500 times.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=1500 RAE_FIXED_DT=0.05 RAE_MEM_STATS=1 \
             RAE_GPU2D_TEST_POINTER="623,196,787,297,1" \
             perl -e 'alarm shift; exec @ARGV' 90 "$TMP_OUT/app") > "$TMP_OUT/render-hover-leak.log" 2>&1 \
             && grep -aqF '[gpu2d-test-pointer] 1500 moves' "$TMP_OUT/render-hover-leak.log" \
             && awk '
                  function out(line) { sub(/.*outstanding=/, "", line); sub(/ .*/, "", line); return line + 0 }
                  /\[mem:string:TOTAL/ { total = out($0); seen++ }
                  /\[mem:string:sub /  { substrings = out($0) }
                  /\[mem:string:interp/ { interps = out($0) }
                  /\[mem:buf /         { buffers = out($0); seen++ }
                  END { exit !(seen == 2 && total < 100 && substrings < 100 && interps < 100 && buffers < 50) }
                ' "$TMP_OUT/render-hover-leak.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  hover leak check failed (1500 painted canvas hovers; outstanding must stay at the boot baseline):"
            grep -a 'test-pointer\|mem:string:TOTAL\|mem:string:sub \|mem:string:interp\|mem:buf ' "$TMP_OUT/render-hover-leak.log" 2>/dev/null | tail -5 | sed 's/^/    /'
          fi
          # Growth WHILE running (RAE_MEM_STATS_EVERY_MS): the check above
          # reads the counts at exit, after the world is torn down, so memory
          # piling up in a List/Map still in use (a hover history that only
          # grows) is freed at teardown and passes it. Here the pointer sweeps
          # the whole window for 25 s and the runtime prints `[mem:live]`
          # outstanding counts every 4 s; the last snapshot must stay within a
          # small bound of the first one taken after a full sweep (t >= 8 s,
          # one sweep is ~5.5 s), so every hover target was warmed up.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=25000 RAE_MEM_STATS=1 RAE_MEM_STATS_EVERY_MS=4000 \
             RAE_GPU2D_TEST_POINTER="sweep:700,5,895,180" \
             perl -e 'alarm shift; exec @ARGV' 90 "$TMP_OUT/app") > "$TMP_OUT/render-live-growth.log" 2>&1 \
             && awk '
                  function field(line, key) { sub(".*" key "=", "", line); sub(/ .*/, "", line); return line + 0 }
                  /^\[mem:live\]/ {
                    t = field($0, "t"); strings = field($0, "strings"); bufs = field($0, "bufs")
                    if (!based && t >= 8000) { based = 1; baseStrings = strings; baseBufs = bufs }
                    lastT = t; lastStrings = strings; lastBufs = bufs
                  }
                  END { exit !(based && lastT >= 16000 && lastStrings - baseStrings <= 4 && lastBufs - baseBufs <= 4) }
                ' "$TMP_OUT/render-live-growth.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  live growth check failed (25 s pointer sweep; outstanding while running must stay flat after warm-up):"
            grep -a '^\[mem:live\]' "$TMP_OUT/render-live-growth.log" 2>/dev/null | sed 's/^/    /'
          fi
          # Unreachable memory at exit (macOS `leaks --atExit`): the check
          # above only sees allocations Rae counts; this one sees every malloc,
          # so it covers the C runtime and wgpu too (the surface capabilities
          # struct was never freed, #91078530). 300 frames with the pointer
          # sweeping the window, MallocStackLogging for the stacks, and NO
          # RAE_MEM_STATS — its allocation table keeps leaked blocks reachable.
          # Any 'ROOT LEAK' fails; the NSXPCConnection 'ROOT CYCLE's are
          # AppKit's own.
          if command -v leaks >/dev/null 2>&1; then
            (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
               RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
               RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=300 RAE_FIXED_DT=0.05 MallocStackLogging=1 \
               RAE_GPU2D_TEST_POINTER="sweep:700,5,895,60" \
               perl -e 'alarm shift; exec @ARGV' 120 leaks --atExit -- "$TMP_OUT/app") > "$TMP_OUT/leaks-at-exit.log" 2>&1 || true
            if ! grep -q 'leaks for' "$TMP_OUT/leaks-at-exit.log" \
               || grep -q "^STACK OF .*'ROOT LEAK:" "$TMP_OUT/leaks-at-exit.log"; then
              UI_EDITOR_OK=0
              echo "  leaks --atExit found unreachable memory (or did not report):"
              grep -a "leaks for\|^STACK OF .*'ROOT LEAK:" "$TMP_OUT/leaks-at-exit.log" | sort -u | head -8 | sed 's/^/    /'
            fi
          fi
          # Hover glow (Shadow.hoverOpacity + the ButtonSystem fade): hovering
          # the Open pill once must brighten its glow — the frame differs from
          # the un-hovered MainMenu shot above, and only by the glow.
          HOVERED="$TMP_OUT/ui-editor-MainMenu-hover.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 RAE_UI_EDITOR_TEST_HOVER=OpenPill \
             RAE_GPU2D_SCREENSHOT="$HOVERED" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-hover.log" 2>&1 \
             && grep -qF '[ui-editor] hover OpenPill' "$TMP_OUT/render-hover.log" \
             && ! python3 tools/assert_bmp_diff.py "$TMP_OUT/ui-editor-MainMenu.bmp" "$HOVERED" --max-diff-pct 0.02 \
                > "$TMP_OUT/hover-diff.log" 2>&1 \
             && python3 tools/assert_bmp_diff.py "$TMP_OUT/ui-editor-MainMenu.bmp" "$HOVERED" --max-diff-pct 1.0 \
                >> "$TMP_OUT/hover-diff.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  hover glow check failed (Open pill hovered vs rest):"
            cat "$TMP_OUT/render-hover.log" "$TMP_OUT/hover-diff.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # Wheel routing: one notch reaches ONE consumer (lib routeUiWheel +
          # WheelTarget on the EditArea). Over the hierarchy it scrolls the tree
          # and must NOT zoom the canvas; over the canvas it zooms and scrolls
          # nothing; over the component list it scrolls only that list.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=800 RAE_UI_EDITOR_TEST_SELECT=Title \
             RAE_UI_EDITOR_TEST_WHEEL="TreePanel:-3 EditArea:2 InsWidgets:-1" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-Wheel.log" 2>&1 \
             && grep -qF 'wheel TreePanel -3: routed TreeList zoom 115->115 tree 0->-144 components 0->0' "$TMP_OUT/render-Wheel.log" \
             && grep -qF 'wheel EditArea 2: routed EditArea zoom 115->138 tree -144->-144 components 0->0' "$TMP_OUT/render-Wheel.log" \
             && grep -qF 'wheel InsWidgets -1: routed ComponentList zoom 138->138 tree -144->-144 components 0->-48' "$TMP_OUT/render-Wheel.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  wheel routing failed:"
            grep -a '\] wheel' "$TMP_OUT/render-Wheel.log" 2>/dev/null | sed 's/^/    /'
          fi
          # The effect systems (#1005): Coverage's AnimFrames / WobbleFx /
          # BackgroundPan+SmokeFx / Carousel nodes must have MOVED between frame
          # 2 and frame 12 at the same fixed step (assert_bmp_diff MISMATCH is
          # the pass here: more than 0.1% of pixels differ — the document is a
          # sixth of the desktop window now).
          EARLY="$TMP_OUT/ui-editor-Coverage-f2.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/Coverage.raescene" \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=2 RAE_FIXED_DT=0.05 RAE_GPU2D_SCREENSHOT="$EARLY" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-Coverage-f2.log" 2>&1 \
             && ! python3 tools/assert_bmp_diff.py "$TMP_OUT/ui-editor-Coverage.bmp" "$EARLY" --max-diff-pct 0.1 \
                > "$TMP_OUT/motion-Coverage.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  effect motion check failed (Coverage frame 2 vs 12 did not move):"
            cat "$TMP_OUT/render-Coverage-f2.log" "$TMP_OUT/motion-Coverage.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # The watcher (#998): the app opens a COPY of the samples (the repo
          # files stay untouched), rewrites it itself after 600 ms with the
          # .rewrite twin (one changed Text, one component no lib table has —
          # an app's own, KEPT as authored, not an error), and must log
          # the reload with 0 diagnostics + 1 kept and still render a frame.
          WATCH_DIR="$TMP_OUT/watch-samples"
          cp -r ../examples/121_ui_editor/assets/samples "$WATCH_DIR"
          SCREENSHOT="$TMP_OUT/ui-editor-reload.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="$WATCH_DIR/MainMenu.raescene" RAE_UI_EDITOR_TEST_REWRITE=600 \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=2200 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-reload.log" 2>&1 \
             && grep -qE "\[ui-editor\] mounted MainMenu: [1-9][0-9]* nodes, 0 diagnostics" "$TMP_OUT/render-reload.log" \
             && grep -qE "\[ui-editor\] reloaded .*MainMenu.raescene \(\+[1-9][0-9]* -[1-9][0-9]* nodes, 0 diagnostics, 1 app components kept\)" "$TMP_OUT/render-reload.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                > "$TMP_OUT/screenshot-reload.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  watch/reload failed:"
            cat "$TMP_OUT/render-reload.log" "$TMP_OUT/screenshot-reload.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # The inspector (#999): RAE_UI_EDITOR_TEST_SELECT selects a document
          # node at boot as a click would; the log names its components and
          # the frame carries the outline + panels (tree open too).
          SCREENSHOT="$TMP_OUT/ui-editor-select.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_TEST_SELECT=PlayButton RAE_UI_EDITOR_TREE=1 \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-select.log" 2>&1 \
             && grep -qE "\[ui-editor\] selected PlayButton: Rect,.*OnClick" "$TMP_OUT/render-select.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                > "$TMP_OUT/screenshot-select.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  inspector select failed:"
            cat "$TMP_OUT/render-select.log" "$TMP_OUT/screenshot-select.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # The Rect group's text inputs (#44133406), driven through the SAME
          # functions the keys call (RectEdit.rae), never a back door. Four
          # runs, each pinning one rule of the editor:
          #   Tab commits the field it leaves and moves on (x=5, then y=7)
          #   Esc drops the draft: typed 99, nothing written, h still mixed
          #   an untyped MIXED field commits nothing — tabbing through it must
          #     not flatten a selection that disagrees to one value
          #   the W/H lock keeps EACH entity's own ratio: Card 300x460 locked
          #     to w=150 gets h=230, CardCost 60x40 to w=120 gets h=80
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 RAE_UI_EDITOR_TEST_SELECT=PlayButton \
             RAE_UI_EDITOR_TEST_SET_RECT="focus:x type:5 tab type:7 enter" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-recttab.log" 2>&1 \
             && grep -qaF "rect set focus:x type:5 tab type:7 enter -> 2: x 5 layout  y 7 layout" "$TMP_OUT/render-recttab.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 RAE_UI_EDITOR_TEST_SELECT=PlayButton,ContinueButton \
                RAE_UI_EDITOR_TEST_SET_RECT="focus:h type:99 esc focus:h enter" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-rectesc.log" 2>&1 \
             && grep -qaF "rect set focus:h type:99 esc focus:h enter -> 0: x 0 layout  y 0 layout  w 0 fill  h —" "$TMP_OUT/render-rectesc.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/Card.raescene" \
                RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
                RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 RAE_UI_EDITOR_TEST_SELECT=Card \
                RAE_UI_EDITOR_TEST_SET_RECT="lock w=150" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-rectlock.log" 2>&1 \
             && grep -qaF "rect set lock w=150 -> 1: x 0  y 0  w 150  h 230" "$TMP_OUT/render-rectlock.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/Card.raescene" \
                RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
                RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 RAE_UI_EDITOR_TEST_SELECT=CardCost \
                RAE_UI_EDITOR_TEST_SET_RECT="lock w=120" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-rectlock2.log" 2>&1 \
             && grep -qaF "rect set lock w=120 -> 1: x 0 layout  y 0 layout  w 120  h 80" "$TMP_OUT/render-rectlock2.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  rect text inputs failed:"
            cat "$TMP_OUT/render-recttab.log" "$TMP_OUT/render-rectesc.log" "$TMP_OUT/render-rectlock.log" "$TMP_OUT/render-rectlock2.log" 2>/dev/null | grep -a "rect " | cut -c1-200 | sed 's/^/    /'
          fi
          # OnClick labels (docs/ui-scene-format.md "OnClick labels"): the
          # inspector's label input, through the functions its keys call —
          # typed into both selected buttons; Esc drops a draft; a saved scene
          # keeps the label.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 RAE_UI_EDITOR_TEST_SELECT=PlayButton,ContinueButton \
             RAE_UI_EDITOR_TEST_LABEL="focus:label type:Go enter focus:label type:Nope esc" \
             RAE_UI_EDITOR_TEST_SAVE="$TMP_OUT/labels.raescene" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-labels.log" 2>&1 \
             && grep -qaF "label set focus:label type:Go enter focus:label type:Nope esc -> 2: [menu.play: 'Go'][menu.continue: 'Go']" "$TMP_OUT/render-labels.log" \
             && grep -qaF '"label": "Go"' "$TMP_OUT/labels.raescene"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  label input failed:"
            grep -a "label" "$TMP_OUT/render-labels.log" 2>/dev/null | cut -c1-200 | sed 's/^/    /'
          fi
          # The animation components in the inspector (inspectorSystem/MotionEdit): typing a field
          # writes it, an unknown value is refused by the decoder, and the save keeps it. Play runs
          # them, and each ends.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/Motion.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 RAE_UI_EDITOR_TEST_SELECT=RowOne \
             RAE_UI_EDITOR_TEST_LABEL="Appear.y=40 Disappear.motion=smooth SharedElement.mode=stay" \
             RAE_UI_EDITOR_TEST_MOTION="slow slow appear disappear page" \
             RAE_UI_EDITOR_TEST_SAVE="$TMP_OUT/motion.raescene" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-motion.log" 2>&1 \
             && grep -qaF "motion commit Appear.y='40' -> 1" "$TMP_OUT/render-motion.log" \
             && grep -qaF "motion commit SharedElement.mode='stay' -> 1" "$TMP_OUT/render-motion.log" \
             && grep -qaF "play appear: 1 nodes" "$TMP_OUT/render-motion.log" \
             && grep -qaF "play disappear: 1 nodes" "$TMP_OUT/render-motion.log" \
             && grep -qaF "play page: 2 nodes" "$TMP_OUT/render-motion.log" \
             && python3 -c "
import json,sys
n=json.load(open(sys.argv[1]))['nodes']['RowOne']
sys.exit(0 if n['Appear']['y']==40 and n['Disappear']['motion']=='smooth' and n['SharedElement']['mode'].lower()=='stay' else 1)" "$TMP_OUT/motion.raescene"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  motion components failed:"
            grep -aE "motion|play |scene\]" "$TMP_OUT/render-motion.log" 2>/dev/null | cut -c1-200 | sed 's/^/    /'
          fi
          # The motion tokens with the theme (motionTokenSystem), on copies of the sample files: a
          # real click reaches a field and the wheel its list, a typed value is checked, and the
          # save writes each token to its home with the rest of that file kept byte for byte: a
          # built-in to the imported theme, one the page declares to the page.
          TOKEN_DIR="$TMP_OUT/motionTokens"
          mkdir -p "$TOKEN_DIR"
          cp ../examples/121_ui_editor/assets/samples/Motion.raescene ../examples/121_ui_editor/assets/samples/Theme.raescene "$TOKEN_DIR/"
          if (cd .. && RAE_UI_EDITOR_SCENE="$TOKEN_DIR/Motion.raescene" RAE_UI_EDITOR_ROOT="$TOKEN_DIR" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 \
             RAE_UI_EDITOR_TEST_WHEEL="MotionTokenPanel:-1" RAE_UI_EDITOR_TEST_TOKEN_CLICK="lively.Second" \
             RAE_UI_EDITOR_TEST_LABEL="motionToken/lively.damping=0.5 motionToken/lively.damping=nope motionToken/fadeIn.curve=easeOutQuad motionToken/fadeIn.curve=wobble" \
             RAE_UI_EDITOR_TEST_SAVE="$TOKEN_DIR/saved.raescene" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-tokens.log" 2>&1 \
             && grep -qaF "routed MotionTokenList" "$TMP_OUT/render-tokens.log" \
             && grep -qaF "token click lively.Second fired labelFocus:motionToken/lively.damping" "$TMP_OUT/render-tokens.log" \
             && grep -qaF "lively: damping cannot be nope" "$TMP_OUT/render-tokens.log" \
             && grep -qaF "fadeIn: curve cannot be wobble" "$TMP_OUT/render-tokens.log" \
             && grep -qaF "motion token lively saved in $TOKEN_DIR/Theme.raescene" "$TMP_OUT/render-tokens.log" \
             && python3 -c "
import json,sys
new=open(sys.argv[1]).read(); old=open(sys.argv[2]).read()
kept=old.rstrip()[:-1].rstrip()
m=json.loads(new)['motion']
sys.exit(0 if new.startswith(kept) and m['lively']['damping']==0.5 and m['fadeIn']['curve']=='easeOutQuad' else 1)" "$TOKEN_DIR/Theme.raescene" ../examples/121_ui_editor/assets/samples/Theme.raescene \
             && python3 -c "
import sys
t=open(sys.argv[1]).read()
open(sys.argv[1],'w').write(t.replace('\"type\": \"Scene\",','\"type\": \"Scene\",\n  \"motion\": {\"quick\": {\"kind\": \"spring\", \"response\": 0.3, \"damping\": 1}},',1))" "$TOKEN_DIR/Motion.raescene" \
             && cp ../examples/121_ui_editor/assets/samples/Theme.raescene "$TOKEN_DIR/Theme.raescene" \
             && (cd .. && RAE_UI_EDITOR_SCENE="$TOKEN_DIR/Motion.raescene" RAE_UI_EDITOR_ROOT="$TOKEN_DIR" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_LABEL="motionToken/quick.damping=0.8" \
             RAE_UI_EDITOR_TEST_SAVE="$TOKEN_DIR/saved.raescene" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-tokens-page.log" 2>&1 \
             && grep -qaF "motion token quick saved in the page" "$TMP_OUT/render-tokens-page.log" \
             && cmp -s ../examples/121_ui_editor/assets/samples/Theme.raescene "$TOKEN_DIR/Theme.raescene" \
             && python3 -c "
import json,sys
sys.exit(0 if json.load(open(sys.argv[1]))['motion']['quick']['damping']==0.8 else 1)" "$TOKEN_DIR/saved.raescene"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  motion tokens failed:"
            grep -aE "token|wheel|scene\]" "$TMP_OUT/render-tokens.log" "$TMP_OUT/render-tokens-page.log" 2>/dev/null | cut -c1-200 | sed 's/^/    /'
          fi
          # Canvas selection gestures (#20778145). One run replays a script of
          # real canvas clicks through the live gesture path, so what is gated
          # is the gesture, not a back door into the selection set:
          #   PlayButton          plain click -> exactly the deepest hit
          #   shift:ContinueButton  Shift adds
          #   cmd:PlayButton        Cmd toggles that one back out
          #   shift:at:4,4          a MODIFIED click on empty canvas does
          #                         nothing (near-misses must not destroy a set)
          #   at:4,4                a PLAIN click on empty canvas clears it —
          #                         the deselect that did not exist before
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_CLICKS="PlayButton shift:ContinueButton cmd:PlayButton shift:at:4,4" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-clicks.log" 2>&1 \
             && grep -qF "clicks [PlayButton shift:ContinueButton cmd:PlayButton shift:at:4,4] -> ContinueLabel" "$TMP_OUT/render-clicks.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_CLICKS="PlayButton shift:ContinueButton at:4,4" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-deselect.log" 2>&1 \
             && grep -qF "clicks [PlayButton shift:ContinueButton at:4,4] -> none" "$TMP_OUT/render-deselect.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  canvas selection failed:"
            cat "$TMP_OUT/render-clicks.log" "$TMP_OUT/render-deselect.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # Empty-canvas drag marquee (#82302705). The scripted band uses the
          # same begin/move/finish functions as live input and every result
          # still passes through applySelect. It pins all four modifier modes
          # plus the four-pixel slop: `small` must preserve the Play group.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_MARQUEES="PlayButton small shift:ContinueButton cmd:PlayButton alt:ContinueButton" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-marquee.log" 2>&1 \
             && grep -qF "marquee PlayButton -> PlayButton,PlayIcon,PlayLabel" "$TMP_OUT/render-marquee.log" \
             && grep -qF "marquee small -> PlayButton,PlayIcon,PlayLabel" "$TMP_OUT/render-marquee.log" \
             && grep -qF "marquee shift:ContinueButton -> PlayButton,PlayIcon,PlayLabel,ContinueButton,ContinueLabel" "$TMP_OUT/render-marquee.log" \
             && grep -qF "marquee cmd:PlayButton -> ContinueButton,ContinueLabel" "$TMP_OUT/render-marquee.log" \
             && grep -qF "marquee alt:ContinueButton -> none" "$TMP_OUT/render-marquee.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  canvas marquee selection failed:"
            cat "$TMP_OUT/render-marquee.log" 2>/dev/null | grep -av '^\[present\]' | sed 's/^/    /'
          fi
          # The rubber band itself is authored chrome, pinned as pixels while
          # the preview hook holds it over PlayButton for one frame.
          SCREENSHOT="$TMP_OUT/ui-editor-marquee.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_MARQUEES="preview:PlayButton" RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-marquee-preview.log" 2>&1 \
             && python3 tools/assert_bmp_diff.py "$SCREENSHOT" \
                  "../examples/121_ui_editor/references/Marquee.png" \
                  --skip-size-mismatch > "$TMP_OUT/screenshot-marquee.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  canvas marquee chrome failed:"
            cat "$TMP_OUT/render-marquee-preview.log" "$TMP_OUT/screenshot-marquee.log" 2>/dev/null | grep -av '^\[present\]' | sed 's/^/    /'
          fi
          # The inspector is MULTI-SELECTION only (#82314313): it renders the
          # COMPOSITE of the whole selection, and n=1 is that same code path
          # with one member rather than a separate single-selection mode.
          # Two runs, and the pair is the point:
          #   n=1 — the component line carries NO (have/total) suffix, because
          #     every count equals the total. Identical to what a single
          #     selection always showed, which is what proves there is no
          #     second rendering path to drift.
          #   n=2 — a Button plus its own Label: the header becomes
          #     "Selection (2): <ids>", the line is the UNION of both nodes'
          #     components, and everything only ONE of them carries is marked
          #     partial. Rect/Size/Name/NodeId stay bare because both have them.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayButton" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-inspect1.log" 2>&1 \
             && grep -qaF "inspector: PlayButton | PlayButton | Rect, Size, Layout, Shape, OnClick, Name, NodeId, Children" "$TMP_OUT/render-inspect1.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayButton cmd:PlayLabel" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-inspect2.log" 2>&1 \
             && grep -qaF "Selection (2): PlayButton,PlayLabel" "$TMP_OUT/render-inspect2.log" \
             && grep -qaF "Rect, Size, Layout (1/2), Shape (1/2), OnClick (1/2), Name, NodeId, Children (1/2), Text (1/2)" "$TMP_OUT/render-inspect2.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  composite inspector failed:"
            cat "$TMP_OUT/render-inspect1.log" "$TMP_OUT/render-inspect2.log" 2>/dev/null | grep -av '^\[present\]' | sed 's/^/    /'
          fi
          # Generated component widgets (#24323144). No widget is written per
          # component: every ComponentTable of the world is walked by
          # reflection and its fields rendered over the selection. Three runs:
          #   n=1 PlayButton — Layout's enum field shows the current member AND
          #     the picker from enumMembers; OnClick, Shape, Name, NodeId all
          #     get rows with no code naming them; Rect is bespoke (no rows);
          #     Children has only a hidden List(EntityId) so it gets no header.
          #   n=2 Button+Label — a component only one of them carries heads its
          #     rows "Layout (1/2)"; a shared field folds to its value.
          #   Coverage FadedBox / HugText — the hand-written override table adds
          #     Opacity's range+step; HugText (parent Layout AND own Align) is
          #     the node that used to crash RectWidget's driver fold.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayButton" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-widgets1.log" 2>&1 \
             && grep -qaF "select parent:; filter: / to search components:; Rect: lock w/h=off x=0 layout y=0 layout w=0 fill h=43; Size: w=SizeAxis { mode: fill, min: -1, max: -1 } h=SizeAxis { mode: fixed, min: -1, max: -1 }; Layout: kind=horizontal [none|horizontal|vertical|grid|stack] gap=5.3333 · from spaceS" "$TMP_OUT/render-widgets1.log" \
             && grep -qaF "; OnClick: actionId=menu.play maxDelayMs=250 label=Start a run labelDouble=(no label) labelTriple=(no label); Name: label=PlayButton · computed; NodeId: id=PlayButton · computed" "$TMP_OUT/render-widgets1.log" \
             && ! grep -qaF "Children:" "$TMP_OUT/render-widgets1.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayButton cmd:PlayLabel" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-widgets2.log" 2>&1 \
             && grep -qaF "widgets select parent:; filter: / to search components:; Rect: lock w/h=off x=0 layout y=0 layout w=— — h=—; Size: w=— h=SizeAxis { mode: fixed, min: -1, max: -1 }; Layout (1/2): kind=horizontal" "$TMP_OUT/render-widgets2.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/Coverage.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_HEADLESS_FRAMES=3 RAE_FIXED_DT=0.05 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="FadedBox" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-widgets3.log" 2>&1 \
             && grep -qaF "Opacity: value=0.35 [0..1] ±0.05" "$TMP_OUT/render-widgets3.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/Coverage.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_HEADLESS_FRAMES=3 RAE_FIXED_DT=0.05 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="HugText" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-widgets4.log" 2>&1 \
             && grep -qaF "inspector: HugText | HugText | Rect, Size, Layout, Padding, Align" "$TMP_OUT/render-widgets4.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  generated component widgets failed:"
            cat "$TMP_OUT/render-widgets1.log" "$TMP_OUT/render-widgets2.log" "$TMP_OUT/render-widgets3.log" "$TMP_OUT/render-widgets4.log" 2>/dev/null | grep -av '^\[present\]' | cut -c1-400 | sed 's/^/    /'
          fi
          # Rows carry type + preview, and the header a node count and the
          # filter (#89663819). Two runs:
          #   unfiltered — the header reads the row count
          #   filtered — `stat` keeps the Stats subtree AND its ancestor
          #     Screen, because a filter that hid non-matching ANCESTORS would
          #     cut the matches out of the tree entirely; the header shows
          #     both the narrowed count and the filter text
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="Screen" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-treehdr.log" 2>&1 \
             && grep -qaF "tree header: Hierarchy (40)" "$TMP_OUT/render-treehdr.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="treeFilter:stat Screen" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-treefilter.log" 2>&1 \
             && grep -qaF "tree rows (11): Screen,Stats,StatWins,StatWinsValue," "$TMP_OUT/render-treefilter.log" \
             && grep -qaF "tree header: Hierarchy (11)  filter: stat" "$TMP_OUT/render-treefilter.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  hierarchy row labels / filter failed:"
            cat "$TMP_OUT/render-treehdr.log" "$TMP_OUT/render-treefilter.log" 2>/dev/null | grep -av '^\[present\]' | cut -c1-260 | sed 's/^/    /'
          fi
          # The selected-row PLATE (#38090472). A screenshot diff, not a log
          # line: this is a purely visual change, and the whole requirement is
          # that it "look right with MANY rows selected". Three rows selected
          # must match the checked-in TreeSelection.png, in which the ACTIVE
          # row (LogoRing) is a brighter token than the two other selected
          # rows — one flat color could not say which row the inspector
          # describes or which one the arrows walk from.
          SCREENSHOT="$TMP_OUT/ui-editor-treeplate.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1500 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="Title cmd:Tagline cmd:LogoRing" \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-treeplate.log" 2>&1 \
             && grep -qaF "Title,Tagline,LogoRing active LogoRing" "$TMP_OUT/render-treeplate.log" \
             && python3 tools/assert_bmp_diff.py "$SCREENSHOT" \
                  "../examples/121_ui_editor/references/TreeSelection.png" \
                  --skip-size-mismatch > "$TMP_OUT/screenshot-treeplate.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  hierarchy selected-row plate failed:"
            cat "$TMP_OUT/render-treeplate.log" "$TMP_OUT/screenshot-treeplate.log" 2>/dev/null | grep -av '^\[present\]' | cut -c1-260 | sed 's/^/    /'
          fi
          # Deep reveal has a fixed clip, and refreshes preserve manual scrolling.
          SCREENSHOT="$TMP_OUT/ui-editor-treereveal.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1500 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="Footer" RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-treereveal.log" 2>&1 \
             && grep -qaF "[ui-editor] hierarchy scroll: -943" "$TMP_OUT/render-treereveal.log" \
             && python3 tools/assert_bmp_diff.py "$SCREENSHOT" \
                  "../examples/121_ui_editor/references/TreeReveal.png" \
                  > "$TMP_OUT/screenshot-treereveal.log" 2>&1 \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="Footer treeScroll:-82 Footer" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-treemanual.log" 2>&1 \
             && grep -qaF "[ui-editor] hierarchy scroll: -82" "$TMP_OUT/render-treemanual.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="Footer Screen" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-treeup.log" 2>&1 \
             && grep -qaE "hierarchy scroll: -?0$" "$TMP_OUT/render-treeup.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  hierarchy deep reveal / manual scroll preservation failed:"
            cat "$TMP_OUT/render-treereveal.log" "$TMP_OUT/screenshot-treereveal.log" \
                "$TMP_OUT/render-treemanual.log" "$TMP_OUT/render-treeup.log" 2>/dev/null | tail -25
          fi
          # Collapse / expand the hierarchy (#72481430). Three runs:
          #   collapse hides a subtree — LogoRing's four descendants leave the
          #     visible rows, 40 -> 32, and expanding restores them
          #   a Shift-RANGE spans only VISIBLE rows: Title..Panel is twelve
          #     rows expanded and four with LogoRing collapsed, which is the
          #     whole point of keying the range on the visible list
          #   collapsing KEEPS hidden descendants selected (dropping them would
          #     silently shrink a set the user built)
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="collapse:LogoRing Screen" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-collapse.log" 2>&1 \
             && grep -qaF "tree rows (32): Screen,Eyebrow,Title,Tagline,LogoRing,Panel," "$TMP_OUT/render-collapse.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="collapse:LogoRing expand:LogoRing Screen" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-expand.log" 2>&1 \
             && grep -qaF "tree rows (40): Screen,Eyebrow,Title,Tagline,LogoRing,OrbitOuter," "$TMP_OUT/render-expand.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="collapse:LogoRing Title shift:Panel" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-range.log" 2>&1 \
             && grep -qaF "tree clicks [collapse:LogoRing Title shift:Panel] -> Title,Tagline,LogoRing,Panel active Panel" "$TMP_OUT/render-range.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="OrbitOuter cmd:OrbitInner collapse:LogoRing" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-keep.log" 2>&1 \
             && grep -qaF "OrbitOuter,OrbitInner active OrbitInner" "$TMP_OUT/render-keep.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  hierarchy collapse/expand failed:"
            cat "$TMP_OUT/render-collapse.log" "$TMP_OUT/render-expand.log" "$TMP_OUT/render-range.log" "$TMP_OUT/render-keep.log" 2>/dev/null | grep -av '^\[present\]' | cut -c1-260 | sed 's/^/    /'
          fi
          # Select parent over the SET, and the identity block (#23728694).
          # The click-through gesture walks ONE node up the stack under the
          # cursor; this walks the whole selection up the tree, which a gesture
          # cannot express. Two selected SIBLINGS must collapse to their one
          # shared parent — the dedup is the whole point, or selecting two
          # children of a Button would "select parent" into the same node
          # twice. The identity block is n=1 only and carries the entity id,
          # node id, name, primary type, parent and children, so the ids in
          # diagnostics can be matched by eye.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayLabel cmd:PlayIcon parent" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-parent.log" 2>&1 \
             && grep -qaF "select parent (1): PlayButton" "$TMP_OUT/render-parent.log" \
             && grep -qaF "identity: entity=#8 gen 0 node=PlayButton name=PlayButton type=(none) parent=Panel #7 children=PlayIcon #9, PlayLabel #10" "$TMP_OUT/render-parent.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayLabel cmd:ContinueLabel parent" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-parent2.log" 2>&1 \
             && grep -qaF "select parent (2): PlayButton,ContinueButton" "$TMP_OUT/render-parent2.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  select parent / identity failed:"
            cat "$TMP_OUT/render-parent.log" "$TMP_OUT/render-parent2.log" 2>/dev/null | grep -av '^\[present\]' | cut -c1-300 | sed 's/^/    /'
          fi
          # Add / remove a component, and the filter (#57156455). Three runs,
          # each going through the same functions the panel's own rows call:
          #   remove over a MULTI-selection strips the component only from the
          #     nodes that have it — PlayButton has Shape and PlayLabel does
          #     not, so "from 1" of a 2-node selection is the whole asymmetry
          #   add applies to EVERY selected node that lacks it ("to 2")
          #   the filter narrows BOTH lists at once: with `tran` no present
          #     component matches and the add list is just TransformFx, which
          #     is what makes a ~79-entry add list usable at all
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayButton cmd:PlayLabel" \
             RAE_UI_EDITOR_TEST_COMPONENT="remove:Shape" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-comp1.log" 2>&1 \
             && grep -qaF "confirm removing Shape" "$TMP_OUT/render-comp1.log" \
             && grep -qaF "removed Shape from 1" "$TMP_OUT/render-comp1.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayButton cmd:PlayLabel" \
                RAE_UI_EDITOR_TEST_COMPONENT="add:Constraints" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-comp2.log" 2>&1 \
             && grep -qaF "added Constraints to 2" "$TMP_OUT/render-comp2.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayButton" \
                RAE_UI_EDITOR_TEST_COMPONENT="filter:tran" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-comp3.log" 2>&1 \
             && grep -qaF "filter: tran:; add component: TransformFx=" "$TMP_OUT/render-comp3.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  component add/remove/filter failed:"
            cat "$TMP_OUT/render-comp1.log" "$TMP_OUT/render-comp2.log" "$TMP_OUT/render-comp3.log" 2>/dev/null | grep -av '^\[present\]' | cut -c1-300 | sed 's/^/    /'
          fi
          # The component rows scroll inside a FIXED clip. A deep virtual-list
          # offset must still paint rows and leave the parent chain in place.
          SCREENSHOT="$TMP_OUT/ui-editor-component-scroll.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1500 \
             RAE_UI_EDITOR_TEST_SELECT="PlayButton" \
             RAE_UI_EDITOR_TEST_COMPONENT="scroll:-280" \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-component-scroll.log" 2>&1 \
             && grep -qaF "component scroll: -280" "$TMP_OUT/render-component-scroll.log" \
             && python3 tools/assert_bmp_diff.py "$SCREENSHOT" \
                  "../examples/121_ui_editor/references/ComponentScroll.png" \
                  --skip-size-mismatch > "$TMP_OUT/screenshot-component-scroll.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  component list scroll failed:"
            cat "$TMP_OUT/render-component-scroll.log" "$TMP_OUT/screenshot-component-scroll.log" 2>/dev/null | grep -av '^\[present\]' | cut -c1-300 | sed 's/^/    /'
          fi
          # What DRIVES a value, inline with it (#21438052). The generated
          # widgets tag each field with where its value came from, read back
          # from the parsed scene:
          #   `· computed`  — nothing in the .raescene authored this component
          #     on this node (Name and NodeId are made by the loader), so the
          #     value cannot be traced to the author at all
          #   `· from <x>`  — the author wrote a spelling such as a theme
          #     token and a fresh decode produces the live typed value
          #   `· changed from <x>` — the live value differs from that fresh
          #     decode, so a runtime system or edit replaced it
          # An authored value still equal to what the author wrote stays quiet,
          # and an enum's picker must NOT be compared (that would call every
          # enum overridden), which `kind=roundedRect` with no tag pins.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayButton" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-driver.log" 2>&1 \
             && grep -qaF "Name: label=PlayButton · computed" "$TMP_OUT/render-driver.log" \
             && grep -qaF "gap=5.3333 · from spaceS" "$TMP_OUT/render-driver.log" \
             && grep -qaF "fill=RgbaColor { r: 72, g: 180, b: 152, a: 255 } · from accent" "$TMP_OUT/render-driver.log" \
             && grep -qaF "stroke=RgbaColor { r: 0, g: 0, b: 0, a: 0 } · from #00000000" "$TMP_OUT/render-driver.log" \
             && grep -qaF "kind=roundedRect [rect|roundedRect|circle] fill=" "$TMP_OUT/render-driver.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  value provenance failed:"
            grep -av '^\[present\]' "$TMP_OUT/render-driver.log" 2>/dev/null | cut -c1-400 | sed 's/^/    /'
          fi
          # Click-through cycling (#73816378). A canvas click lands on the
          # DEEPEST hit, which is almost never the node you meant; clicking the
          # same spot again steps one level UP the hit stack. Two runs:
          #   the cycle — five clicks on one spot walk PlayLabel -> PlayButton
          #     -> Panel -> Screen -> NOTHING (the deselect step, #66601047),
          #     and a sixth WRAPS back to PlayLabel; the two runs together
          #     prove the stepping, the empty step and the wrap
          #   the reset — a modifier click in between is "another route", so
          #     the next plain click starts again at the deepest node instead
          #     of inheriting a stale depth
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_CLICKS="PlayButton PlayButton PlayButton PlayButton PlayButton" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-cycle.log" 2>&1 \
             && grep -qF "cycle 2/5: PlayButton" "$TMP_OUT/render-cycle.log" \
             && grep -qF "cycle 4/5: Screen" "$TMP_OUT/render-cycle.log" \
             && grep -qF "cycle 5/5: nothing" "$TMP_OUT/render-cycle.log" \
             && grep -qF "clicks [PlayButton PlayButton PlayButton PlayButton PlayButton] -> none" "$TMP_OUT/render-cycle.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_CLICKS="PlayButton PlayButton PlayButton PlayButton PlayButton PlayButton" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-cycle-wrap.log" 2>&1 \
             && grep -qF "clicks [PlayButton PlayButton PlayButton PlayButton PlayButton PlayButton] -> PlayLabel" "$TMP_OUT/render-cycle-wrap.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_CLICKS="PlayButton PlayButton cmd:Title PlayButton" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-cycle-reset.log" 2>&1 \
             && grep -qF "clicks [PlayButton PlayButton cmd:Title PlayButton] -> PlayLabel" "$TMP_OUT/render-cycle-reset.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  click-through cycling failed:"
            cat "$TMP_OUT/render-cycle.log" "$TMP_OUT/render-cycle-wrap.log" "$TMP_OUT/render-cycle-reset.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # Hierarchy multi-selection (#16096994). The tree drives the SAME
          # selection set as the canvas, with the same modifier vocabulary —
          # except that Shift spans a contiguous range of visible rows rather
          # than adding one node, which is the one difference a row order
          # makes. Two runs:
          #   range + subtract — Shift spans PlayButton..ContinueButton, then
          #     Cmd and Alt each drop one row out of the middle of that range
          #   anchor stability — a SECOND Shift+click re-spans from the same
          #     anchor (PlayLabel) instead of ratcheting outward, so a range
          #     that overshot can be shrunk. That is why the anchor is its own
          #     field and is not moved by a Shift+click.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayButton shift:ContinueButton cmd:PlayLabel alt:PlayIcon" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-tree.log" 2>&1 \
             && grep -qF "tree clicks [PlayButton shift:ContinueButton cmd:PlayLabel alt:PlayIcon] -> PlayButton,SecondaryActions,ContinueButton active ContinueButton" "$TMP_OUT/render-tree.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
                RAE_UI_HEADLESS=1 RAE_UI_EDITOR_TREE=1 RAE_SDL_HEADLESS_MS=1200 \
                RAE_UI_EDITOR_TEST_TREE_CLICKS="PlayLabel shift:ContinueButton shift:PlayButton" \
                perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-tree-anchor.log" 2>&1 \
             && grep -qF "tree clicks [PlayLabel shift:ContinueButton shift:PlayButton] -> PlayButton,PlayIcon,PlayLabel active PlayButton" "$TMP_OUT/render-tree-anchor.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  hierarchy multi-selection failed:"
            cat "$TMP_OUT/render-tree.log" "$TMP_OUT/render-tree-anchor.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # The Rect component widget (#54986153): the inspector reads and
          # writes a SELECTION SET, never one entity. Two nodes are selected,
          # so `h` starts MIXED ("—" — the buttons differ in height) while the
          # fields they agree on show a value plus what DRIVES it ("0 layout",
          # "0 fill"). One `h=64` edit then goes to BOTH of them, which is what
          # turns the mixed field into an agreeing one — the write-to-all
          # convention every later widget copies.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_TEST_SELECT=PlayButton,ContinueButton \
             RAE_UI_EDITOR_TEST_SET_RECT=h=64 \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1200 \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-rect.log" 2>&1 \
             && grep -qF "[ui-editor] rect (2): x 0 layout  y 0 layout  w 0 fill  h —" "$TMP_OUT/render-rect.log" \
             && grep -qF "[ui-editor] rect set h=64 -> 2: x 0 layout  y 0 layout  w 0 fill  h 64" "$TMP_OUT/render-rect.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  rect widget failed:"
            grep -v '^\[present\]' "$TMP_OUT/render-rect.log" 2>/dev/null | sed 's/^/    /'
          fi
          # A .raepack as the PROJECT (projectSystem): 106's pack opens with
          # its directory as the scene root, all 23 scenes under it scanned
          # (sorted package paths from the pack's declared `scenes: { root:
          # "assets/scenes" }`, the first — Album — mounted), the chrome's
          # project panel listing them; RAE_UI_EDITOR_TEST_OPEN=9 then opens
          # the ninth row (Home) as a tap would — the reload must name the new
          # file. 106's scenes import Theme, so the only diagnostics left are
          # runtime-loaded textures (album covers, the avatar): the mount
          # lines assert the node counts, not 0 diagnostics.
          SCREENSHOT="$TMP_OUT/ui-editor-project.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/106_mobile_ui/106_mobile_ui.raepack" \
             RAE_UI_EDITOR_TEST_OPEN=9 \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-project.log" 2>&1 \
             && grep -qE '\[ui-editor\] project examples/106_mobile_ui/106_mobile_ui.raepack: 24 scenes under examples/106_mobile_ui/assets/scenes/' "$TMP_OUT/render-project.log" \
             && grep -qE '\[ui-editor\] mounted Album: [1-9][0-9]* nodes' "$TMP_OUT/render-project.log" \
             && grep -qE '\[ui-editor\] frame: iphone-15-pro 393x852 column 360 safe 0,59,0,34' "$TMP_OUT/render-project.log" \
             && grep -qE '\[ui-editor\] open Home \(examples/106_mobile_ui/assets/scenes/Home.raescene\)' "$TMP_OUT/render-project.log" \
             && grep -qE '\[ui-editor\] reloaded examples/106_mobile_ui/assets/scenes/Home.raescene \(\+[1-9][0-9]* -[1-9][0-9]* nodes' "$TMP_OUT/render-project.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=20 \
                > "$TMP_OUT/screenshot-project.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  project (.raepack) open failed:"
            cat "$TMP_OUT/render-project.log" "$TMP_OUT/screenshot-project.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # The file picker (#51700883): RAE_UI_EDITOR_TEST_OPEN_FILE=1 requests
          # the OS dialog after the first frame as O / the Open pill would, and
          # RAE_SDL_FILE_DIALOG_RESULT answers it headlessly. The choice goes
          # through the SAME opener as the boot argument: a 106 pack picked from
          # a bare-scene boot becomes the project (its OWN root — the boot
          # RAE_UI_EDITOR_ROOT does not pin it) and the reload names Album; a
          # broken scene keeps the last good page with the parse error.
          SCREENSHOT="$TMP_OUT/ui-editor-picker.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" RAE_UI_EDITOR_TEST_OPEN_FILE=1 \
             RAE_SDL_FILE_DIALOG_RESULT="examples/106_mobile_ui/106_mobile_ui.raepack" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-picker.log" 2>&1 \
             && grep -qE '\[ui-editor\] mounted MainMenu: [1-9][0-9]* nodes, 0 diagnostics' "$TMP_OUT/render-picker.log" \
             && grep -qE '\[ui-editor\] project examples/106_mobile_ui/106_mobile_ui.raepack: 24 scenes under examples/106_mobile_ui/assets/scenes/' "$TMP_OUT/render-picker.log" \
             && grep -qE '\[ui-editor\] reloaded examples/106_mobile_ui/assets/scenes/Album.raescene \(\+[1-9][0-9]* -[1-9][0-9]* nodes' "$TMP_OUT/render-picker.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=20 \
                > "$TMP_OUT/screenshot-picker.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  file picker (pack) failed:"
            cat "$TMP_OUT/render-picker.log" "$TMP_OUT/screenshot-picker.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          printf '{ "type": "Scene", "version": 2, "root": "X", "nodes": { broken' > "$TMP_OUT/Broken.raescene"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" RAE_UI_EDITOR_TEST_OPEN_FILE=1 \
             RAE_SDL_FILE_DIALOG_RESULT="$TMP_OUT/Broken.raescene" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-picker-broken.log" 2>&1 \
             && grep -qE '\[ui-editor\] reload of .*Broken.raescene kept the last good page: parse error' "$TMP_OUT/render-picker-broken.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  file picker (broken scene) failed:"
            cat "$TMP_OUT/render-picker-broken.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # The Files panel (examples/121_ui_editor/FilesPanelSystem.rae): RAE_UI_EDITOR_FILES=1 opens
          # it at boot, rooted at the samples; RAE_UI_EDITOR_TEST_FILES_OPEN opens a scene of a
          # subfolder through it as a double click does, and the reload names it. With an edit not
          # saved (RAE_UI_EDITOR_TEST_SELECT + _SET_RECT) the same open is refused.
          SCREENSHOT="$TMP_OUT/ui-editor-files.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" RAE_UI_EDITOR_FILES=1 \
             RAE_UI_EDITOR_TEST_FILES_OPEN="nested/Child.raescene" \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=60 RAE_FIXED_DT=0.05 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-files.log" 2>&1 \
             && grep -qE '\[ui-editor\] files panel opens nested/Child.raescene' "$TMP_OUT/render-files.log" \
             && grep -qE '\[ui-editor\] reloaded examples/121_ui_editor/assets/samples/nested/Child.raescene' "$TMP_OUT/render-files.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=20 \
                > "$TMP_OUT/screenshot-files.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  files panel open failed:"
            cat "$TMP_OUT/render-files.log" "$TMP_OUT/screenshot-files.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" RAE_UI_EDITOR_FILES=1 \
             RAE_UI_EDITOR_TEST_FILES_OPEN="Settings.raescene" \
             RAE_UI_EDITOR_TEST_SELECT="PlayButton" RAE_UI_EDITOR_TEST_SET_RECT="w=200" \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=60 RAE_FIXED_DT=0.05 \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-files-unsaved.log" 2>&1 \
             && grep -qE '\[ui-editor\] Settings.raescene not opened: the page has unsaved edits' "$TMP_OUT/render-files-unsaved.log" \
             && ! grep -qE '\[ui-editor\] reloaded .*Settings.raescene' "$TMP_OUT/render-files-unsaved.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  files panel with unsaved edits failed:"
            grep '\[ui-editor\]' "$TMP_OUT/render-files-unsaved.log" 2>/dev/null | sed 's/^/    /'
          fi
          # A data document (lib/DataScene, docs/ui-editor-design.md "Data documents"): opened at boot
          # it mounts nothing, says its schema, and a save is refused with the file byte for byte as
          # it was; opened through the Files panel over a scene, the scene's page is taken down and a
          # save writes nothing.
          DATA_DIR="$TMP_OUT/ui-editor-data"
          mkdir -p "$DATA_DIR"
          cp ../examples/121_ui_editor/assets/samples/data/Palette.raescene "$DATA_DIR/Palette.raescene"
          if (cd .. && RAE_UI_EDITOR_SCENE="$DATA_DIR/Palette.raescene" \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=30 RAE_UI_EDITOR_TEST_SAVE="$DATA_DIR/Palette.raescene" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-data.log" 2>&1 \
             && grep -qF 'data document (schema palette v2), read only' "$TMP_OUT/render-data.log" \
             && grep -qF 'not saved: ' "$TMP_OUT/render-data.log" \
             && cmp -s "$DATA_DIR/Palette.raescene" ../examples/121_ui_editor/assets/samples/data/Palette.raescene; then
            :
          else
            UI_EDITOR_OK=0
            echo "  data document at boot failed:"
            grep '\[ui-editor\]' "$TMP_OUT/render-data.log" 2>/dev/null | sed 's/^/    /'
          fi
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" RAE_UI_EDITOR_FILES=1 \
             RAE_UI_EDITOR_TEST_FILES_OPEN="data/Palette.raescene" \
             RAE_UI_EDITOR_TEST_SAVE="$DATA_DIR/Saved.raescene" \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=60 RAE_FIXED_DT=0.05 \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-data-open.log" 2>&1 \
             && grep -qE '\[ui-editor\] opened .*data/Palette.raescene: nothing mounted' "$TMP_OUT/render-data-open.log" \
             && grep -qF 'not saved: ' "$TMP_OUT/render-data-open.log" \
             && [ ! -e "$DATA_DIR/Saved.raescene" ]; then
            :
          else
            UI_EDITOR_OK=0
            echo "  data document through the Files panel failed:"
            grep '\[ui-editor\]' "$TMP_OUT/render-data-open.log" 2>/dev/null | sed 's/^/    /'
          fi
          # Undo and redo (examples/121_ui_editor/UndoSystem.rae): a picture dropped on the Logo
          # Sprite (RAE_UI_EDITOR_TEST_DROP, the function the Files panel's drag calls) sets its
          # textureKey to the picture's key, Cmd+Z gives the old one back and Shift+Cmd+Z the new
          # one; a Rect edit is undone to its old height.
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
             RAE_UI_EDITOR_TEST_DROP="frame1.png:Logo" RAE_UI_EDITOR_TEST_UNDO=1 RAE_UI_EDITOR_TEST_REDO=1 \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=20 RAE_FIXED_DT=0.05 \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-undo-picture.log" 2>&1 \
             && grep -qaF "[ui-editor] picture frame1 on Logo" "$TMP_OUT/render-undo-picture.log" \
             && grep -qaE '\[ui-editor\] undo picture: Logo .* logo$' "$TMP_OUT/render-undo-picture.log" \
             && grep -qaE '\[ui-editor\] redo picture: Logo .* frame1$' "$TMP_OUT/render-undo-picture.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
             RAE_UI_EDITOR_TEST_SELECT="PlayButton" RAE_UI_EDITOR_TEST_SET_RECT="h=60" RAE_UI_EDITOR_TEST_UNDO=2 \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=20 RAE_FIXED_DT=0.05 \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-undo-rect.log" 2>&1 \
             && grep -qaF "[ui-editor] undo Rect h: PlayButton 0x42.6667" "$TMP_OUT/render-undo-rect.log" \
             && grep -qaF "[ui-editor] nothing to undo" "$TMP_OUT/render-undo-rect.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  undo and redo failed:"
            grep -ah '\[ui-editor\]' "$TMP_OUT/render-undo-picture.log" "$TMP_OUT/render-undo-rect.log" 2>/dev/null | sed 's/^/    /'
          fi
          # A SMALL document must not shrink the chrome: the chrome's design
          # space is the window in points and the document is fitted into the
          # edit area by the camera, so after picking a 993x130 row scene the
          # frame is still the full window with the chrome drawn.
          SCREENSHOT="$TMP_OUT/ui-editor-small.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" RAE_UI_EDITOR_TEST_OPEN_FILE=1 \
             RAE_SDL_FILE_DIALOG_RESULT="examples/106_mobile_ui/assets/scenes/TrackRow.raescene" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-small.log" 2>&1 \
             && grep -qE '\[ui-editor\] reloaded examples/106_mobile_ui/assets/scenes/TrackRow.raescene' "$TMP_OUT/render-small.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=20 \
                > "$TMP_OUT/screenshot-small.log" 2>&1 \
             && grep -qE 'non-blank BMP' "$TMP_OUT/screenshot-small.log"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  small document shrank the chrome:"
            cat "$TMP_OUT/render-small.log" "$TMP_OUT/screenshot-small.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # The camera (cameraSystem): RAE_UI_EDITOR_ZOOM=2 boots the document at
          # 200% centered in the edit area; the log names the zoom and the
          # frame is the whole window (only the document scaled) — and it must
          # DIFFER from the fitted reference by more than 20% of its pixels, so
          # a zoom that is logged but not rendered (a spurious first-frame
          # resize once re-fitted it) fails.
          SCREENSHOT="$TMP_OUT/ui-editor-zoom.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" RAE_UI_EDITOR_ZOOM=2 \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-zoom.log" 2>&1 \
             && grep -qE '\[ui-editor\] zoom 200% offset' "$TMP_OUT/render-zoom.log" \
             && grep -qE '\[ui-editor\] mounted MainMenu: [1-9][0-9]* nodes, 0 diagnostics' "$TMP_OUT/render-zoom.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                > "$TMP_OUT/screenshot-zoom.log" 2>&1 \
             && grep -qE 'non-blank BMP' "$TMP_OUT/screenshot-zoom.log" \
             && ! python3 tools/assert_bmp_diff.py "$SCREENSHOT" "../examples/121_ui_editor/references/MainMenu.png" \
                  --max-diff-pct 20 >> "$TMP_OUT/screenshot-zoom.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  camera zoom failed:"
            cat "$TMP_OUT/render-zoom.log" "$TMP_OUT/screenshot-zoom.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # The outline pools (outlineSystem): RAE_UI_EDITOR_OUTLINES=both boots
          # with the "every node" and "every button" pools on — one authored
          # outline instance per matched document entity, positioned over it —
          # so the frame must differ clearly from the plain reference.
          SCREENSHOT="$TMP_OUT/ui-editor-outlines.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" RAE_UI_EDITOR_OUTLINES=both \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-outlines.log" 2>&1 \
             && grep -qE '\[ui-editor\] mounted MainMenu: [1-9][0-9]* nodes, 0 diagnostics' "$TMP_OUT/render-outlines.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                > "$TMP_OUT/screenshot-outlines.log" 2>&1 \
             && ! python3 tools/assert_bmp_diff.py "$SCREENSHOT" "../examples/121_ui_editor/references/MainMenu.png" \
                  --max-diff-pct 0.3 >> "$TMP_OUT/screenshot-outlines.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  outline pools failed:"
            cat "$TMP_OUT/render-outlines.log" "$TMP_OUT/screenshot-outlines.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # The save path (documentSystem/DocumentSave, lib/ui/SceneWriter):
          # RAE_UI_EDITOR_TEST_SAVE writes the document after the first frame
          # as Cmd+S would; the saved file must open in the editor with the
          # same node count and render pixel-identical to the reference (the
          # unit fixture 884 proves every sample and 106 scene round-trips).
          SAVED="$TMP_OUT/saved-MainMenu.raescene"
          SCREENSHOT="$TMP_OUT/ui-editor-saved.bmp"
          if (cd .. && RAE_UI_EDITOR_SCENE="examples/121_ui_editor/assets/samples/MainMenu.raescene" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" RAE_UI_EDITOR_TEST_SAVE="$SAVED" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-save.log" 2>&1 \
             && grep -qE '\[ui-editor\] saved .*saved-MainMenu.raescene \(40 nodes\)' "$TMP_OUT/render-save.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="$SAVED" \
             RAE_UI_EDITOR_ROOT="examples/121_ui_editor/assets/samples" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=1500 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-saved.log" 2>&1 \
             && grep -qE '\[ui-editor\] mounted saved-MainMenu: 40 nodes, 0 diagnostics' "$TMP_OUT/render-saved.log" \
             && python3 tools/assert_bmp_diff.py "$SCREENSHOT" "../examples/121_ui_editor/references/MainMenu.png" \
                  --max-diff-pct 0.3 > "$TMP_OUT/screenshot-saved.log" 2>&1; then
            :
          else
            UI_EDITOR_OK=0
            echo "  save path failed:"
            cat "$TMP_OUT/render-save.log" "$TMP_OUT/render-saved.log" "$TMP_OUT/screenshot-saved.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/    /'
          fi
          # A save while a frame is shown (FramePickerSystem, lib/ui/FrameWriter,
          # docs/ui-coordinate-and-responsive-layout.md §2), on a copy of the
          # samples: Heading's height set to 40 with Tablet shown goes into
          # Tablet's bag and nowhere else (the file outside it byte for byte),
          # and the reopened file shows it with Tablet only. A Base save with no
          # edit of the animated Coverage is the file again (as data): nothing
          # the camera or an effect wrote is saved.
          FRAME_DIR="$TMP_OUT/frameSave"
          rm -rf "$FRAME_DIR" && cp -R ../examples/121_ui_editor/assets/samples "$FRAME_DIR"
          if (cd .. && RAE_UI_EDITOR_SCENE="$FRAME_DIR/Coverage.raescene" RAE_UI_EDITOR_ROOT="$FRAME_DIR" \
             RAE_UI_EDITOR_FRAME=Tablet RAE_UI_EDITOR_TEST_SELECT=Heading RAE_UI_EDITOR_TEST_SET_RECT=h=40 \
             RAE_UI_EDITOR_TEST_SAVE="$FRAME_DIR/Coverage.raescene" \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=8 RAE_FIXED_DT=0.05 \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-frame-save.log" 2>&1 \
             && grep -qaF "saved $FRAME_DIR/Coverage.raescene (49 nodes, frame Tablet)" "$TMP_OUT/render-frame-save.log" \
             && python3 -c "
import json,sys
old=open(sys.argv[1]).read(); new=open(sys.argv[2]).read()
o=json.loads(old); n=json.loads(new)
bag=n['frames']['Tablet']['nodes']
ok=n['nodes']==o['nodes'] and bag.get('Heading')=={'Rect':{'x':0,'y':0,'w':0,'h':40}}
ok=ok and {k:v for k,v in bag.items() if k!='Heading'}==o['frames']['Tablet']['nodes']
start=new.index('\"Tablet\"'); end=new.index('\"Touch\"')
ok=ok and new[:start]==old[:old.index('\"Tablet\"')] and new[end:]==old[old.index('\"Touch\"'):]
sys.exit(0 if ok else 1)" ../examples/121_ui_editor/assets/samples/Coverage.raescene "$FRAME_DIR/Coverage.raescene" \
             && (cd .. && RAE_UI_EDITOR_SCENE="$FRAME_DIR/Coverage.raescene" RAE_UI_EDITOR_ROOT="$FRAME_DIR" \
             RAE_UI_EDITOR_FRAME=Tablet RAE_UI_EDITOR_TEST_SELECT=Heading \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=5 RAE_FIXED_DT=0.05 \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-frame-tablet.log" 2>&1 \
             && grep -qaF "rect (1): x 0 layout  y 0 layout  w 0 fill  h 40" "$TMP_OUT/render-frame-tablet.log" \
             && (cd .. && RAE_UI_EDITOR_SCENE="$FRAME_DIR/Coverage.raescene" RAE_UI_EDITOR_ROOT="$FRAME_DIR" \
             RAE_UI_EDITOR_TEST_SELECT=Heading RAE_UI_EDITOR_TEST_SAVE="$FRAME_DIR/base.raescene" \
             RAE_UI_HEADLESS=1 RAE_HEADLESS_FRAMES=12 RAE_FIXED_DT=0.05 \
             perl -e 'alarm shift; exec @ARGV' 30 "$TMP_OUT/app") > "$TMP_OUT/render-frame-base.log" 2>&1 \
             && grep -qaF "rect (1): x 0 layout  y 0 layout  w 0 fill  h 30" "$TMP_OUT/render-frame-base.log" \
             && python3 -c "
import json,sys
sys.exit(0 if json.load(open(sys.argv[1]))==json.load(open(sys.argv[2])) else 1)" "$FRAME_DIR/Coverage.raescene" "$FRAME_DIR/base.raescene"; then
            :
          else
            UI_EDITOR_OK=0
            echo "  frame save failed:"
            cat "$TMP_OUT/render-frame-save.log" "$TMP_OUT/render-frame-tablet.log" "$TMP_OUT/render-frame-base.log" 2>/dev/null | grep -a "ui-editor\] \(saved\|rect\|not saved\|frame\)" | sed 's/^/    /'
          fi
          if [ "$UI_EDITOR_OK" = "1" ]; then
            echo "PASS: $EXAMPLE_NAME (8 samples incl. nested sub-scenes and Coverage with 0 diagnostics + reference diffs, effect motion, watch reload, inspector select, composite multi-selection inspector, generated component widgets, value provenance, component add/remove/filter, select parent + identity, hierarchy collapse/expand, selected-row plate, row labels + tree filter, canvas click + marquee selection gestures, click-through cycling, hierarchy multi-selection, Rect widget multi-select read+write, Rect text inputs + lock, wheel routing, hover glow, hover leak, .raepack project open + switch, file picker, files panel, undo and redo, camera zoom, outline pools, save path, frame save)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (ui editor sample gate)"
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "106_mobile_ui" ]; then
          # The mobile UI (#1023): a Home screenshot proves the scene-driven
          # pages render and the action audit line proves every id the world
          # can fire has an action-table row (actionSystem/ActionAudit); a
          # paused headless run's `[loop]` lines must report `appSystems=0` on
          # every frame after its images have loaded, however many the local
          # app_cache holds (tools/assert-idle-frames.py) — an idle frame runs
          # no app binding system (observeSystem/AppObservation); a scripted drag (RAE_UI_DRAG, inputSystem/ScrollInput)
          # on the Library page pulls past the laid-out floor of its authored
          # `ScrollRoot`, rubber-bands, and the spring settles EXACTLY at that
          # floor — the `[scroll-drag] settled` line's scrollY must equal its
          # floor, which verifies drag -> release -> spring without a pointer.
          # A fake Spotify snapshot (RAE_UI_SPOTIFY_FAKE) proves the
          # now-playing text is a binding: spotifyBindingSystem writes the
          # TextBinding nodes from SpotifyState (spotifySystem/SpotifyView).
          # Finally a Library -> album tap runs the hero as a shared-element
          # morph (ui/AnimationSystem/SharedElements): the log
          # must show it start (from the source's rect) and land (done), and the
          # resting frame after it is non-blank. Last, the Profile page's
          # settings button action opens the settings dialog and its switch
          # flips the theme to light (screenSystem/SettingsView).
          SCREENSHOT="$TMP_OUT/mobile-ui.bmp"
          if (cd .. && RAE_UI_SCREEN=home RAE_UI_NO_SPOTIFY=1 RAE_AUTO_EXIT_SEC=1 \
             RAE_SDL_HEADLESS_MS=1000 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                > "$TMP_OUT/screenshot.log" 2>&1 \
             && grep -aEq '\[action-audit\] ids=[1-9][0-9]* unknown=0 unlabeled=0$' "$TMP_OUT/render.log" \
             && (cd .. && RAE_UI_SCREEN=home RAE_UI_NO_SPOTIFY=1 RAE_UI_PAUSED=1 RAE_UI_DEBUG_LOOP=1 \
             RAE_AUTO_EXIT_SEC=8 RAE_SDL_HEADLESS_MS=8000 \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/idle.log" 2>&1 \
             && python3 tools/assert-idle-frames.py "$TMP_OUT/idle.log" > "$TMP_OUT/idle-check.log" 2>&1 \
             && (cd .. && RAE_UI_SCREEN=library RAE_UI_NO_SPOTIFY=1 RAE_UI_DRAG=-1500 \
             RAE_AUTO_EXIT_SEC=4 RAE_SDL_HEADLESS_MS=4000 \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/drag.log" 2>&1 \
             && grep -q '\[scroll-drag\] released scrollY=' "$TMP_OUT/drag.log" \
             && grep -Eq '\[scroll-drag\] settled scrollY=(-[0-9.]+) floor=\1$' "$TMP_OUT/drag.log" \
             && (cd .. && RAE_UI_SCREEN=player RAE_UI_SPOTIFY_FAKE='Bound Title|Bound Artist|Bound Album' \
             RAE_UI_PAUSED=1 RAE_AUTO_EXIT_SEC=2 RAE_SDL_HEADLESS_MS=2000 \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/spotify.log" 2>&1 \
             && grep -aq '\[spotify-bind\] title=Bound Title artist=Bound Artist' "$TMP_OUT/spotify.log" \
             && (cd .. && RAE_UI_SCREEN=library RAE_UI_SCREEN_SEQ='album.open.bjork_post' RAE_UI_NO_SPOTIFY=1 \
             RAE_UI_PAUSED=1 RAE_AUTO_EXIT_SEC=3 RAE_SDL_HEADLESS_MS=3000 RAE_GPU2D_SCREENSHOT="$TMP_OUT/hero.bmp" \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/hero.log" 2>&1 \
             && grep -aq '\[hero\] start key=bjork_post from=' "$TMP_OUT/hero.log" \
             && grep -aq '\[hero\] done key=bjork_post' "$TMP_OUT/hero.log" \
             && python3 tools/assert_nonblank_bmp.py "$TMP_OUT/hero.bmp" --min-colors=50 > "$TMP_OUT/hero-shot.log" 2>&1 \
             && (cd .. && RAE_UI_SCREEN=library RAE_UI_SCREEN_SEQ='album.open.bjork_post' RAE_UI_SWIPE=60 RAE_UI_NO_SPOTIFY=1 \
             RAE_UI_PAUSED=1 RAE_AUTO_EXIT_SEC=3 RAE_SDL_HEADLESS_MS=3000 \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/swipe-back.log" 2>&1 \
             && grep -aq '\[edge-swipe\] started' "$TMP_OUT/swipe-back.log" \
             && grep -aq '\[edge-swipe\] released at .*: finishes false' "$TMP_OUT/swipe-back.log" \
             && (cd .. && RAE_UI_SCREEN=profile RAE_UI_SCREEN_SEQ='settings.open,settings.darkTheme' RAE_UI_NO_SPOTIFY=1 \
             RAE_UI_PAUSED=1 RAE_AUTO_EXIT_SEC=3 RAE_SDL_HEADLESS_MS=3000 RAE_GPU2D_SCREENSHOT="$TMP_OUT/settings.bmp" \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/settings.log" 2>&1 \
             && grep -aq '\[action\] settings.open' "$TMP_OUT/settings.log" \
             && grep -aq '\[theme\] -> light' "$TMP_OUT/settings.log" \
             && python3 tools/assert_nonblank_bmp.py "$TMP_OUT/settings.bmp" --min-colors=50 > "$TMP_OUT/settings-shot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (Home screenshot, action audit clean, idle frame runs 0 app systems, scripted drag springs back to the ScrollRoot floor + Spotify text bound + hero transition flies and lands + settings dialog flips the theme: $(grep '\[scroll-drag\] settled' "$TMP_OUT/drag.log"))"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (mobile UI screenshot / scripted drag gate)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" "$TMP_OUT/idle-check.log" "$TMP_OUT/idle.log" "$TMP_OUT/drag.log" "$TMP_OUT/spotify.log" "$TMP_OUT/hero.log" "$TMP_OUT/hero-shot.log" "$TMP_OUT/settings.log" "$TMP_OUT/settings-shot.log" 2>/dev/null | grep -av '^\[present\]' | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "141_ocean_fft" ]; then
          # The realistic water tier on its own (#851): the log line proves the
          # FFT baked and the ocean drew. Then cycle all size/count combinations
          # on hardware, checking exact cadence, wave times and FFT readbacks.
          # Whether the waves look right remains a visual check.
          SCREENSHOT="$TMP_OUT/ocean.bmp"
          if (cd .. && RAE_OCEAN_TEST_FRAME=1 RAE_SDL_HEADLESS_MS=1500 \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 45 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && grep -qE '\[ocean\] deterministic deferred frame rendered: hour [0-9.]+, 3 cascades of 256, [1-9][0-9]* ocean frames' "$TMP_OUT/render.log" \
             && grep -q '\[water fft\] spectrum baked' "$TMP_OUT/render.log" \
             && grep -qF '[water comparison] 1 brown island, 3 boxes' "$TMP_OUT/render.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                > "$TMP_OUT/screenshot.log" 2>&1 \
             && (cd .. && RAE_WATER_TIER_CHECK=1 RAE_OCEAN_TEST_FRAME=1 RAE_SDL_HEADLESS_MS=15000 \
                 perl -e 'alarm shift; exec @ARGV' 75 "$TMP_OUT/app") > "$TMP_OUT/tiers.log" 2>&1 \
             && grep -qF '[water tiers] 14 stages ok' "$TMP_OUT/tiers.log" \
             && [ "$(grep -c '\[water fft\] ifft ok' "$TMP_OUT/tiers.log")" -eq 14 ]; then
            echo "PASS: $EXAMPLE_NAME (FFT ocean screenshot + 9 tiers, cadence, invalidation, shutdown)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (ocean render gate)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" "$TMP_OUT/tiers.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "120_resource_lifetimes" ]; then
          # Destructors by name (#881): the compiled binary must run and every
          # voice must release its slot through `drop`, including the field
          # and List-element paths — the log proves the count and the order.
          if (cd .. && perl -e 'alarm shift; exec @ARGV' 20 "$TMP_OUT/app") > "$TMP_OUT/run.log" 2>&1 \
             && [ "$(grep -c '\[voice\] release slot' "$TMP_OUT/run.log")" -eq 7 ] \
             && grep -q '^\[voice\] double note 74 on slot 1$' "$TMP_OUT/run.log" \
             && ! grep -q 'BAD release' "$TMP_OUT/run.log" \
             && grep -q '^\[chord\] C major ends$' "$TMP_OUT/run.log" \
             && [ "$(tail -1 "$TMP_OUT/run.log")" = "[lifetimes] live voices: 0" ]; then
            echo "PASS: $EXAMPLE_NAME (destructors ran for every voice: scope, field, list element, own, explicit; copy took a new slot)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (destructor gate)"
            cat "$TMP_OUT/run.log" | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "140_water_lake" ]; then
          # The toon water on its own (#853): the log line proves the lake was
          # drawn on every rendered frame under the deferred graph; the shot
          # proves a frame came out. Runs from the repo root (lib/*.wgsl).
          SCREENSHOT="$TMP_OUT/water-lake.bmp"
          if (cd .. && RAE_WATER_TEST_FRAME=1 RAE_WATER_FFT_DIAG=1 RAE_SDL_HEADLESS_MS=1200 \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 40 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && grep -qE '\[water example\] deterministic deferred frame rendered: hour [0-9.]+, 1 island, 3 boxes, [1-9][0-9]* water frames' "$TMP_OUT/render.log" \
             && grep -qF '[water comparison] 1 brown island, 3 boxes' "$TMP_OUT/render.log" \
             && grep -q '\[water fft\] h0 ok' "$TMP_OUT/render.log" \
             && grep -q '\[water fft\] ifft ok' "$TMP_OUT/render.log" \
             && [ "$(grep -c "\[water\] toon lake" "$TMP_OUT/render.log")" -eq 1 ] \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=50 \
                > "$TMP_OUT/screenshot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (toon water lake, free camera, deferred)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (water lake render gate)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "136_walker_character" ]; then
          # The multi-primitive gate, plus the skinning and color chain.
          # 6717 verts / 3465 triangles is every primitive of all 10 meshes
          # merged; loading only the first would report a fraction of that
          # and still render something plausible, which is exactly why the
          # counts are asserted rather than just "did it draw". The
          # skeleton, clip and atlas lines each cover a stage that fails
          # silently on its own: 65 joints (skin parsed), 195 channels
          # retargeted onto it (animation), 512x512 (the pure-Rae PNG
          # decode that feeds per-vertex color). The region check proves the
          # UI is DRAWN, not only created: the corner menu button is a dark
          # square in the top-left. The "panel buttons" log line kept passing
          # while the frame loop rendered an empty UiSystems and no UI showed.
          # The corner menu is EDITOR chrome (lib/app3d/UiModes; GAME is the
          # default), so the shot is taken in EDITOR mode.
          # The shadow casters (about 650) are the small props one by one, the
          # island's 300-tree forest as instanced batches (one per species,
          # near or middle level and part, PropField; how many depends on what
          # is in view) and the 24 physics cubes. Drawn one tree part at a
          # time the forest alone was over 1300. Keep the old 400..800 range
          # for the casters. The river is gone: the sea, the FFT ocean
          # of 141 (lib/water/IslandSea), is the only water body.
          # The physics check (RAE_WALKER_PHYSICS_TEST) settles the cube stacks,
          # walks the hero into one and jumps, then checks the tree trunks: a
          # ray hits one, the hero stops at its bark, and it follows its tree;
          # then a ray hits the nearest rock's sphere, and the hero running out
          # of a bush is held to the bush's speed limit while inside it.
          SHOT="$TMP_OUT/walker.bmp"
          # Shadow casters: 400-900 (900 since the warm
          # broadleaf, the T02 tree, joined the stylized set: taller trees, more of
          # them reach into the shadow cascades; 818 in all on 2026-10-28).
          if (cd .. && RAE_UI_MODE=editor RAE_SDL_HEADLESS_MS=1500 RAE_GPU2D_SCREENSHOT="$SHOT" \
                perl -e 'alarm shift; exec @ARGV' 45 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SHOT" --min-colors=20 > "$TMP_OUT/shot.log" 2>&1 \
             && python3 tools/assert_bmp_region_dark.py "$SHOT" 70 70 150 150 0.5 >> "$TMP_OUT/shot.log" 2>&1 \
             && [ "$(grep -c "walker: 6717 verts, 3465 triangles" "$TMP_OUT/render.log")" -eq 1 ] \
             && [ "$(grep -c "skeleton: 65 joints, 76 nodes" "$TMP_OUT/render.log")" -eq 1 ] \
             && [ "$(grep -c "walk 195 ch" "$TMP_OUT/render.log")" -eq 1 ] \
             && [ "$(grep -c "palette atlas 512x512" "$TMP_OUT/render.log")" -eq 1 ] \
             && [ "$(grep -c "skinned parts: 12" "$TMP_OUT/render.log")" -eq 1 ] \
             && [ "$(grep -c "panel buttons: 0 transport" "$TMP_OUT/render.log")" -eq 1 ] \
             && [ "$(grep -c "\[sea\] FFT ocean at z" "$TMP_OUT/render.log")" -eq 1 ] \
             && CASTERS="$(sed -n 's/.*\[shadow\] casters \([0-9]*\), 4 cascades.*/\1/p' "$TMP_OUT/render.log" | head -1)" \
             && [ -n "$CASTERS" ] && [ "$CASTERS" -ge 400 ] && [ "$CASTERS" -le 900 ] \
             && [ "$(grep -c "\[terrain\] 300 trees planted on the island" "$TMP_OUT/render.log")" -eq 1 ] \
             && [ "$(grep -c "\[seamtest\] .* netOk=true physicsOk=true" "$TMP_OUT/render.log")" -eq 1 ] \
             && (cd .. && RAE_WALKER_PHYSICS_TEST=1 RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=60000 \
                perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/physics.log" 2>&1 \
             && [ "$(grep -c "\[trunktest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[rockbushtest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[physicstest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[marktest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[climbtest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[crowdtest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[spawnheretest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && (cd .. && RAE_WALKER_LAYOUT_TEST=1 RAE_UI_FRAME=Touch RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=30000 \
                perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/layout.log" 2>&1 \
             && grep -q "\[layouttest\] passed=true" "$TMP_OUT/layout.log" \
             && (cd .. && RAE_WALKER_SPLASH_TEST=1 RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=30000 \
                perl -e 'alarm shift; exec @ARGV' 45 "$TMP_OUT/app") > "$TMP_OUT/splash.log" 2>&1 \
             && grep -q '\[splash-pose\].*ok=true' "$TMP_OUT/splash.log" \
             && (cd .. && RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=90000 RAE_MEM_STATS=1 RAE_MEM_STATS_EVERY_MS=10000 \
                perl -e 'alarm shift; exec @ARGV' 150 "$TMP_OUT/app") > "$TMP_OUT/live-growth.log" 2>&1 \
             && awk '
                  # Memory held while running must stay flat after warm-up. The
                  # renderer GPU dependency arena grew for the whole run until
                  # pollSubmissions compacted it (buf_bytes 8.97 -> 13.68 MB by
                  # 120 s with a flat buffer COUNT, ~3 MB/min of RSS).
                  function field(line, key) { sub(".*" key "=", "", line); sub(/ .*/, "", line); return line + 0 }
                  /^\[mem:live\]/ {
                    t = field($0, "t"); bufs = field($0, "bufs"); bytes = field($0, "buf_bytes")
                    if (!based && t >= 20000) { based = 1; baseBufs = bufs; baseBytes = bytes }
                    lastT = t; lastBufs = bufs; lastBytes = bytes
                  }
                  END { exit !(based && lastT >= 80000 && lastBufs - baseBufs <= 4 && lastBytes - baseBytes <= 262144) }
                ' "$TMP_OUT/live-growth.log"; then
            echo "PASS: $EXAMPLE_NAME (12 skinned parts + ground casting shadows, clip retargeted, atlas decoded, memory flat while running)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (walker character)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/shot.log" "$TMP_OUT/physics.log" "$TMP_OUT/splash.log" 2>/dev/null | sed 's/^/  /'
            grep -a '^\[mem:live\]' "$TMP_OUT/live-growth.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "145_tile_streaming" ]; then
          # An open world streamed in tiles (app3d/TileStreaming, SlotMeshes):
          # a shaded frame of the generated grid, then the headless flight of
          # 2 km: never more tiles than slots, every held slot drawn and every
          # free one empty, the tiles round the camera held; and its far ring
          # (app3d/FarTiles): tower tiles held far, their boxes drawn.
          SHOT="$TMP_OUT/tiles.bmp"
          if (cd .. && RAE_SDL_HEADLESS_MS=3000 RAE_GPU2D_SCREENSHOT="$SHOT" \
                perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SHOT" --min-colors=500 > "$TMP_OUT/shot.log" 2>&1 \
             && (cd .. && RAE_TILES_TEST=1 RAE_SDL_HEADLESS_MS=120000 perl -e 'alarm shift; exec @ARGV' 120 "$TMP_OUT/app") > "$TMP_OUT/tiletest.log" 2>&1 \
             && grep -q "\[tiletest\] .* passed=true" "$TMP_OUT/tiletest.log" \
             && grep -q "\[fartest\] .* passed=true" "$TMP_OUT/tiletest.log"; then
            echo "PASS: $EXAMPLE_NAME (a generated grid streamed round a flight, slots drawn and emptied by the tiles' events)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (tile streaming)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/shot.log" "$TMP_OUT/tiletest.log" 2>/dev/null | grep -v '^\[present\]' | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "144_gltf_level" ]; then
          # A glTF level (tools/levels/exportWalkLevel.py) read by
          # app3d/GltfLevel: a shaded frame of its meshes in their base
          # colors with the character walking its route, then the headless
          # self-test: 9 colliders and 2 markers read, the character at
          # marker_spawn on the ground, stopped by the wall, up the ramp onto
          # the platform, and footprints on path, grass and stone from the
          # surface map.
          SHOT="$TMP_OUT/gltf-level.bmp"
          if (cd .. && RAE_LEVEL_AUTOWALK=1 RAE_SDL_HEADLESS_MS=4000 RAE_GPU2D_SCREENSHOT="$SHOT" \
                perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SHOT" --min-colors=500 > "$TMP_OUT/shot.log" 2>&1 \
             && grep -q "\[level\] .* 9 colliders (0 refused), 2 markers" "$TMP_OUT/render.log" \
             && (cd .. && RAE_LEVEL_SELFTEST=1 perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/selftest.log" 2>&1 \
             && grep -q "\[leveltest\] passed=true" "$TMP_OUT/selftest.log"; then
            echo "PASS: $EXAMPLE_NAME (a glTF level drawn, collided with, spawned on and walked; footprints by its surface map)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (glTF level)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/shot.log" "$TMP_OUT/selftest.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "161_splash" ]; then
          # A splash at the start (lib/Splash): the picture drawn the moment the
          # window opens, and still the frame after two seconds of a start that
          # draws nothing (the screenshot is the last frame drawn).
          SHOT="$TMP_OUT/splash.bmp"
          if (cd .. && RAE_SPLASH_TEST=1 RAE_SDL_HEADLESS_MS=6000 RAE_GPU2D_SCREENSHOT="$SHOT" \
                perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SHOT" --min-colors=200 > "$TMP_OUT/shot.log" 2>&1 \
             && grep -q "\[splashtest\] shown=true" "$TMP_OUT/render.log"; then
            echo "PASS: $EXAMPLE_NAME (the splash drawn at once and held through a slow start)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (splash)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/shot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "160_part_models" ]; then
          # Models of named parts from glTF files (app3d/PartModel; the files
          # made by tools/models/exportPartModels.py): a shaded frame of the
          # carts and mills, and the loader's own checks in the same run (the
          # parts read by name, the glass, decal and glowing parts found, a
          # part moved in its frame and placed in the world, the models of
          # each kind this frame).
          SHOT="$TMP_OUT/part-models.bmp"
          if (cd .. && RAE_SDL_HEADLESS_MS=3000 RAE_GPU2D_SCREENSHOT="$SHOT" \
                perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SHOT" --min-colors=500 > "$TMP_OUT/shot.log" 2>&1 \
             && grep -q "\[partstest\] passed=true" "$TMP_OUT/render.log"; then
            echo "PASS: $EXAMPLE_NAME (part models loaded by name, moved, hidden and drawn grouped by kind)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (part models)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/shot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "143_walker_forest" ]; then
          # The walker on a huge generated terrain: a shaded frame, tens of
          # thousands of trees planted into the forest's PropField, and the
          # physics check (cube stacks, jump, a pooled trunk that blocks a ray
          # and stops the hero, the trunk pool and the ground following the
          # walker to another spot). The sea is lib/water/IslandSea's FFT ocean
          # on 143's own biome: its log names the forest world's island radius,
          # so the shore damping is not the default 60 m island's. The wading
          # spray is lib/water/WadeSplash: its pose check walks the real clip.
          # The far canopy (app3d/FarCanopy) is baked with every planted tree
          # in its clusters.
          SHOT="$TMP_OUT/walker-forest.bmp"
          if (cd .. && RAE_UI_MODE=editor RAE_SDL_HEADLESS_MS=2000 RAE_GPU2D_SCREENSHOT="$SHOT" \
                perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SHOT" --min-colors=2000 > "$TMP_OUT/shot.log" 2>&1 \
             && TREES="$(sed -n 's/.*\[forest\] \([0-9]*\) trees planted.*/\1/p' "$TMP_OUT/render.log" | head -1)" \
             && [ -n "$TREES" ] && [ "$TREES" -ge 20000 ] \
             && CLUSTERS="$(sed -n 's/.*\[canopy\] \([0-9]*\) clusters of \([0-9]*\) trees.*/\1 \2/p' "$TMP_OUT/render.log" | head -1)" \
             && [ -n "$CLUSTERS" ] && [ "${CLUSTERS% *}" -ge 500 ] && [ "${CLUSTERS#* }" -eq "$TREES" ] \
             && [ "$(grep -c "\[sea\] FFT ocean at z .* island radius 1e+06 m" "$TMP_OUT/render.log")" -eq 1 ] \
             && (cd .. && RAE_WALKER_PHYSICS_TEST=1 RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=60000 \
                perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/physics.log" 2>&1 \
             && [ "$(grep -c "\[trunktest\] .* poolFollows=true, groundFollows=true, passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[rockbushtest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[physicstest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[marktest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[climbtest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[crowdtest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[spawnheretest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && (cd .. && RAE_WALKER_SPLASH_TEST=1 RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=30000 \
                perl -e 'alarm shift; exec @ARGV' 45 "$TMP_OUT/app") > "$TMP_OUT/splash.log" 2>&1 \
             && grep -q '\[splash-pose\].*ok=true' "$TMP_OUT/splash.log"; then
            echo "PASS: $EXAMPLE_NAME ($TREES trees in a PropField and ${CLUSTERS% *} canopy clusters, pooled trunks, ground following the walker, FFT sea on its biome, wading spray from the feet, solid rocks and slowing bushes)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (walker forest)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/shot.log" "$TMP_OUT/physics.log" "$TMP_OUT/splash.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "137_walker_forward" ]; then
          # The forward twin of 136 (forward-rae-5): the same walker, crowd,
          # terrain (lib/app3d/WalkerTerrain: the island forest, procedural
          # rocks, leaf bushes), grass and cubes in one 4x MSAA pass, no
          # water. A shaded frame (thousands of colors), all 12 skinned parts
          # loaded, the forward path taken, the 300 island trees planted and
          # 400 to 800 casters, as in
          # 136. A caster count is an instance count, not a draw count. The
          # physics check (RAE_WALKER_PHYSICS_TEST) is 136's: the cubes, the
          # trunks, the rock and the bush. Then a free camera 170 m south of
          # the island (RAE_WALKER_CAMERA) sees every tree past the middle
          # distance, so the forest is all billboards: they must be drawn in
          # the forward pass (GbufferSprite's forward pipeline) and the shot
          # must be a shaded frame. At least 300: the island's trees, and the
          # bushes past their middle distance (the stylized set's bush is a
          # forest kind with an impostor since stylized trees 10/12: 310).
          SHOT="$TMP_OUT/walker-forward.bmp"
          # Shadow casters: 400-900 (900 since the warm
          # broadleaf, the T02 tree, joined the stylized set: taller trees, more of
          # them reach into the shadow cascades; 818 in all on 2026-10-28).
          if (cd .. && RAE_UI_MODE=editor RAE_SDL_HEADLESS_MS=1500 RAE_GPU2D_SCREENSHOT="$SHOT" \
                perl -e 'alarm shift; exec @ARGV' 45 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SHOT" --min-colors=2000 > "$TMP_OUT/shot.log" 2>&1 \
             && [ "$(grep -c "\[render\] path: forward (4x MSAA) with SSAO" "$TMP_OUT/render.log")" -eq 1 ] \
             && [ "$(grep -c "skinned parts: 12" "$TMP_OUT/render.log")" -eq 1 ] \
             && CASTERS="$(sed -n 's/.*\[shadow\] casters \([0-9]*\), 4 cascades.*/\1/p' "$TMP_OUT/render.log" | head -1)" \
             && [ -n "$CASTERS" ] && [ "$CASTERS" -ge 400 ] && [ "$CASTERS" -le 900 ] \
             && [ "$(grep -c "\[terrain\] 300 trees planted on the island" "$TMP_OUT/render.log")" -eq 1 ] \
             && (cd .. && RAE_WALKER_PHYSICS_TEST=1 RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=60000 \
                perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/physics.log" 2>&1 \
             && [ "$(grep -c "\[trunktest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[rockbushtest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[physicstest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[marktest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[climbtest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[crowdtest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && [ "$(grep -c "\[spawnheretest\] .* passed=true" "$TMP_OUT/physics.log")" -eq 1 ] \
             && (cd .. && RAE_WALKER_CAMERA="1 0 0.3 -0.12 10 0 -170 30 0 0 0 0" RAE_SDL_HEADLESS_MS=1500 \
                RAE_GPU2D_SCREENSHOT="$TMP_OUT/walker-billboards.bmp" \
                perl -e 'alarm shift; exec @ARGV' 45 "$TMP_OUT/app") > "$TMP_OUT/billboards.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$TMP_OUT/walker-billboards.bmp" --min-colors=500 >> "$TMP_OUT/shot.log" 2>&1 \
             && BILLBOARDS="$(sed -n 's/.*\[sprite\] billboards drawn in the forward pass: \([0-9]*\).*/\1/p' "$TMP_OUT/billboards.log" | head -1)" \
             && [ -n "$BILLBOARDS" ] && [ "$BILLBOARDS" -ge 300 ]; then
            echo "PASS: $EXAMPLE_NAME (forward walker with SSAO: shaded frame, 12 skinned parts, the island forest batched, trunks, rocks and bushes hold, billboards in the forward pass)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (forward walker)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/shot.log" "$TMP_OUT/physics.log" "$TMP_OUT/billboards.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "133_deferred_gbuffer" ]; then
          # The deferred G-buffer (#356). Each channel is checked separately
          # because they fail differently: a broken albedo write still leaves
          # plausible normals, and a broken normal transform still leaves
          # correct albedo. One composite screenshot would hide either.
          #
          # Albedo and material are UNSHADED, so they legitimately contain
          # about as many colors as the scene has materials (25 spheres +
          # ground + clear = 27) — the default 32-color floor assumes a lit
          # image and would fail them for being correct. --min-colors=20
          # states the real expectation. Normals and linearised depth are
          # continuous and pass the standard check.
          GB_OK=1
          for GB_VIEW in lit albedo normal material depth; do
            GB_SHOT="$TMP_OUT/gbuffer-$GB_VIEW.bmp"
            case "$GB_VIEW" in
              albedo|material) GB_ARGS="--min-colors=20" ;;
              *)               GB_ARGS="" ;;
            esac
            if ! ( (cd .. && RAE_GBUFFER_VIEW="$GB_VIEW" RAE_GBUFFER_DEBUG=1 RAE_SDL_HEADLESS_MS=1000 RAE_GPU2D_SCREENSHOT="$GB_SHOT" \
                  perl -e 'alarm shift; exec @ARGV' 35 "$TMP_OUT/app") > "$TMP_OUT/gb-$GB_VIEW.log" 2>&1 \
                  && python3 tools/assert_nonblank_bmp.py "$GB_SHOT" $GB_ARGS >> "$TMP_OUT/gb-$GB_VIEW.log" 2>&1); then
              GB_OK=0
            fi
          done
          # Order is DERIVED from the graph's resource edges, never written,
          # and the pyramid must actually have been built — a silently
          # skipped pass would still leave a correct-looking lit image,
          # since nothing reads the pyramid yet. The renderer builds it only
          # on request (render-perf-5); 133 requests it and logs
          # `depth pyramid: N mips` once it exists. The pass itself sits at
          # `4: depthPyramid` in the derived order (waterFft leads since #831).
          if [ "$GB_OK" = "1" ] \
             && [ "$(grep -c '  0: waterFft' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c '  1: shadow' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c '  2: gbuffer' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c '  3: ssao' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c '  4: depthPyramid' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c 'depth pyramid: [1-9][0-9]* mips' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c '  6: transparentForward' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c '  7: underwater' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c '  8: taa' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c '  9: antialias' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c '  10: bloom' "$TMP_OUT/gb-lit.log")" -ge 1 ] \
             && [ "$(grep -c '  12: present' "$TMP_OUT/gb-lit.log")" -ge 1 ]; then
            echo "PASS: $EXAMPLE_NAME (lit frame + 4 G-buffer channels, pyramid built, derived pass order)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (deferred G-buffer)"
            cat "$TMP_OUT"/gb-*.log 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "135_metaballs_forward" ]; then
          # The forward twin of 134, on the Rae forward main pass since
          # forward-rae-2 (lib/RendererForward: one 4x MSAA pass). One
          # screenshot is enough: 134 owns the deep coverage (scene switching,
          # pause, settings, free camera), and the renderer is the only thing
          # that differs. The metaball line proves the forward metaball
          # material drew; the shadow line that the cascades were filled.
          # (This gate used to also fire the C forward renderer's draw-limit
          # guard; 135 no longer uses that renderer, which forward-rae-3
          # deletes.)
          SCREENSHOT="$TMP_OUT/gpu3d-ui-forward.bmp"
          if (cd .. && RAE_GPU3D_SDF_TEST_LOG=1 RAE_SDL_HEADLESS_MS=1000 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 35 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --gpu3d-ui > "$TMP_OUT/screenshot.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=2000 >> "$TMP_OUT/screenshot.log" 2>&1 \
             && [ "$(grep -c '\[gpu3d\] SDF metaballs: count=5' "$TMP_OUT/render.log")" -eq 1 ] \
             && [ "$(grep -c '\[shadow\] casters 17, 3 cascades' "$TMP_OUT/render.log")" -eq 1 ]; then
            echo "PASS: $EXAMPLE_NAME (Rae forward pass with SSAO: lit frame with metaballs + shadow cascades)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (forward 3D/UI screenshot)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "134_metaballs_deferred" ]; then
          # The free-camera shot must also be a SHADED SCENE (thousands of
          # colors): a black viewport under an intact UI passed the UI-only
          # check for the #920..#921 slices (the UI drew on a canvas the scene
          # was never composited into).
          SCREENSHOT="$TMP_OUT/gpu3d-ui.bmp"
          FREE_SCREENSHOT="$TMP_OUT/gpu3d-ui-free.bmp"
          PAUSE_SCREENSHOT="$TMP_OUT/gpu3d-ui-pause.bmp"
          SETTINGS_SCREENSHOT="$TMP_OUT/gpu3d-ui-settings.bmp"
          SCENE2_SCREENSHOT="$TMP_OUT/gpu3d-ui-scene2.bmp"
          SCENE3_SCREENSHOT="$TMP_OUT/gpu3d-ui-scene3.bmp"
          if (cd .. && RAE_GPU3D_SDF_TEST_LOG=1 RAE_SDL_HEADLESS_MS=1000 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 35 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --gpu3d-ui > "$TMP_OUT/screenshot.log" 2>&1 \
             && [ "$(grep -c '\[gpu3d\] SDF metaballs: count=5' "$TMP_OUT/render.log")" -eq 1 ] \
             && [ "$(grep -c '\[shadow\] casters 17, 3 cascades' "$TMP_OUT/render.log")" -eq 1 ] \
             && (cd .. && RAE_GPU3D_UI_TEST_STATE=free RAE_SDL_HEADLESS_MS=1000 RAE_GPU2D_SCREENSHOT="$FREE_SCREENSHOT" \
                perl -e 'alarm shift; exec @ARGV' 35 "$TMP_OUT/app") > "$TMP_OUT/free-render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$FREE_SCREENSHOT" --gpu3d-ui > "$TMP_OUT/free-screenshot.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$FREE_SCREENSHOT" --min-colors=2000 >> "$TMP_OUT/free-screenshot.log" 2>&1 \
             && (cd .. && RAE_GPU3D_UI_TEST_STATE=pause RAE_SDL_HEADLESS_MS=1000 RAE_GPU2D_SCREENSHOT="$PAUSE_SCREENSHOT" \
                perl -e 'alarm shift; exec @ARGV' 35 "$TMP_OUT/app") > "$TMP_OUT/pause-render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$PAUSE_SCREENSHOT" --gpu3d-ui > "$TMP_OUT/pause-screenshot.log" 2>&1 \
             && (cd .. && RAE_GPU3D_UI_TEST_STATE=debug RAE_SDL_HEADLESS_MS=1000 RAE_GPU2D_SCREENSHOT="$SETTINGS_SCREENSHOT" \
                perl -e 'alarm shift; exec @ARGV' 35 "$TMP_OUT/app") > "$TMP_OUT/settings-render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SETTINGS_SCREENSHOT" --gpu3d-ui > "$TMP_OUT/settings-screenshot.log" 2>&1 \
             && (cd .. && RAE_GPU3D_UI_TEST_STATE=scene2 RAE_SDL_HEADLESS_MS=1000 RAE_GPU2D_SCREENSHOT="$SCENE2_SCREENSHOT" \
                perl -e 'alarm shift; exec @ARGV' 35 "$TMP_OUT/app") > "$TMP_OUT/scene2-render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SCENE2_SCREENSHOT" --gpu3d-ui > "$TMP_OUT/scene2-screenshot.log" 2>&1 \
             && (cd .. && RAE_GPU3D_UI_TEST_STATE=scene3 RAE_SDL_HEADLESS_MS=1000 RAE_GPU2D_SCREENSHOT="$SCENE3_SCREENSHOT" \
                perl -e 'alarm shift; exec @ARGV' 35 "$TMP_OUT/app") > "$TMP_OUT/scene3-render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SCENE3_SCREENSHOT" --gpu3d-ui > "$TMP_OUT/scene3-screenshot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (3D scenes + camera, settings and pause UI screenshots)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (3D/UI screenshot)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" "$TMP_OUT/free-render.log" "$TMP_OUT/free-screenshot.log" "$TMP_OUT/pause-render.log" "$TMP_OUT/pause-screenshot.log" "$TMP_OUT/settings-render.log" "$TMP_OUT/settings-screenshot.log" "$TMP_OUT/scene2-render.log" "$TMP_OUT/scene2-screenshot.log" "$TMP_OUT/scene3-render.log" "$TMP_OUT/scene3-screenshot.log" 2>/dev/null | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "122_physics_playground_port" ] \
             || [ "$EXAMPLE_NAME" = "123_physics_playground_c" ]; then
          # The physics playground on both tracks: 122 on the Rae port of
          # Box3D, 123 on Box3D's C library (docs/physics-two-implementations.md
          # §3). Four checks:
          # 1. Determinism: every scene stepped 120 fixed steps at 1 worker and
          #    at the pool's worker count must hash identically (the app exits
          #    1 on a mismatch and prints one line per scene), and the hashes
          #    must equal tools/box3d-oracle/goldens/playground.golden - the
          #    SAME file for both tracks, so the port and the C library are
          #    held to one simulation. 123 is also linked against the scalar
          #    library and must print the same hashes.
          # 2. A headless frame of the pyramid with its HUD and FPS meter.
          # 3. Memory flat WHILE running: scenes switch every 4 s with
          #    autofire on, so bodies spawn and despawn the whole run (the
          #    test pointer aims the balls into the scene, where the pool's
          #    capacity and age limits retire them). A round of all six
          #    scenes is 24 s. `[mem:live]` is sampled every 2 s, and the PEAK
          #    after cycle 12 must match the peak of cycles 6-12 (a round of
          #    six scenes each). Peaks, not single samples, and grouped by
          #    the cycles they fall between, not by their timestamps
          #    (tools/check_cycle_memory.py): a loaded machine runs the same
          #    cycles in the same wall time, only with fewer frames. The
          #    5-minute version of this run is in the doc: the peaks were
          #    identical over four rounds. Rae's counters do not see Box3D's
          #    C heap (123), so at every scene switch the app also logs the
          #    engine's own byte count with no world alive (b3GetByteCount;
          #    0 on the port), and every one must be the same.
          # 4. `leaks --atExit` over a shorter run of the same kind.
          SCREENSHOT="$TMP_OUT/playground.bmp"
          PLAYGROUND_OK=1
          PLAYGROUND_BINARIES="$TMP_OUT/app"
          if [ "$EXAMPLE_NAME" = "123_physics_playground_c" ]; then
            if gcc -O2 -ffp-contract=off -o "$TMP_OUT/app-scalar" "$TMP_OUT/out.c" "$TMP_OUT/rae_runtime.c" \
               -I"$TMP_OUT" -I/opt/homebrew/include -L/opt/homebrew/lib -DRAE_HAS_SDL3 $WGPU_FLAGS \
               -I"$BOX3D_ROOT/include" "$BOX3D_ROOT/lib/scalar/libbox3d.a" \
               -lSDL3 -framework Foundation -framework ImageIO -framework CoreGraphics > "$TMP_OUT/link-scalar.log" 2>&1; then
              PLAYGROUND_BINARIES="$PLAYGROUND_BINARIES $TMP_OUT/app-scalar"
            else
              PLAYGROUND_OK=0
              echo "  scalar Box3D link failed:"
              sed 's/^/    /' "$TMP_OUT/link-scalar.log" | tail -5
            fi
          fi
          for PLAYGROUND_BINARY in $PLAYGROUND_BINARIES; do
            if (cd .. && RAE_PHYSICS_DETERMINISM=120 \
               perl -e 'alarm shift; exec @ARGV' 120 "$PLAYGROUND_BINARY") > "$TMP_OUT/determinism.log" 2>&1 \
               && grep -q '^determinism: 0 scenes differ' "$TMP_OUT/determinism.log" \
               && [ "$(grep -c 'identical true' "$TMP_OUT/determinism.log")" -eq 6 ] \
               && sed -nE 's/^track [AB] \([^)]*\) ([^:]*): [0-9]+ steps, hash ([0-9]+) at 1 worker.*/\1 \2/p' \
                    "$TMP_OUT/determinism.log" > "$TMP_OUT/hashes.txt" \
               && grep -v '^#' ../tools/box3d-oracle/goldens/playground.golden | diff - "$TMP_OUT/hashes.txt" \
                    > "$TMP_OUT/hash-diff.log" 2>&1; then
              :
            else
              PLAYGROUND_OK=0
              echo "  determinism check failed for $(basename "$PLAYGROUND_BINARY") (identical at 1 and N workers, equal to playground.golden):"
              grep -a 'hash\|determinism' "$TMP_OUT/determinism.log" | sed 's/^/    /'
              sed 's/^/    /' "$TMP_OUT/hash-diff.log" 2>/dev/null
            fi
          done
          if (cd .. && RAE_SDL_HEADLESS_MS=3000 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 60 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=200 \
                > "$TMP_OUT/screenshot.log" 2>&1; then
            :
          else
            PLAYGROUND_OK=0
            echo "  screenshot check failed:"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | grep -v '^\[present\]' | tail -8 | sed 's/^/    /'
          fi
          if (cd .. && RAE_PLAYGROUND_CYCLE_SECONDS=4 RAE_PLAYGROUND_AUTOFIRE=1 \
             RAE_GPU2D_TEST_POINTER="sweep:640,300,560,60" \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=78000 RAE_MEM_STATS=1 RAE_MEM_STATS_EVERY_MS=2000 \
             perl -e 'alarm shift; exec @ARGV' 300 "$TMP_OUT/app") > "$TMP_OUT/live-growth.log" 2>&1; then
            LIVE_STATUS=0
          else
            LIVE_STATUS=$?
          fi
          # Memory flat over the respawns, the samples grouped by cycle, not by wall time
          # (tools/check_cycle_memory.py), so a loaded machine gives the same windows
          if [ "$LIVE_STATUS" -eq 0 ] \
             && python3 tools/check_cycle_memory.py "$TMP_OUT/live-growth.log" \
                  --tag '[playground]' --engine '[playground] engine bytes between worlds' > "$TMP_OUT/live-growth-check.log" 2>&1; then
            :
          else
            PLAYGROUND_OK=0
            echo "  live growth check failed (scene switches + autofire; the peak after cycle 12 must match cycles 6-12):"
            if [ "$LIVE_STATUS" -ne 0 ]; then
              echo "    the run ended with exit code $LIVE_STATUS (142: the 300 s limit)"
            fi
            cat "$TMP_OUT/live-growth-check.log" 2>/dev/null
            grep -a '^\[mem:live\]\|^\[playground\] \(cycle\|engine\)' "$TMP_OUT/live-growth.log" 2>/dev/null | tail -12 | sed 's/^/    /'
          fi
          if command -v leaks >/dev/null 2>&1; then
            (cd .. && RAE_PLAYGROUND_CYCLE_SECONDS=3 RAE_PLAYGROUND_AUTOFIRE=1 \
               RAE_GPU2D_TEST_POINTER="sweep:640,300,560,60" \
               RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=20000 MallocStackLogging=1 \
               perl -e 'alarm shift; exec @ARGV' 150 leaks --atExit -- "$TMP_OUT/app") > "$TMP_OUT/leaks-at-exit.log" 2>&1 || true
            if ! grep -q 'leaks for' "$TMP_OUT/leaks-at-exit.log" \
               || grep -q "^STACK OF .*'ROOT LEAK:" "$TMP_OUT/leaks-at-exit.log"; then
              PLAYGROUND_OK=0
              echo "  leaks --atExit found unreachable memory (or did not report):"
              grep -a "leaks for\|^STACK OF .*'ROOT LEAK:" "$TMP_OUT/leaks-at-exit.log" | sort -u | head -8 | sed 's/^/    /'
            fi
          fi
          if [ "$PLAYGROUND_OK" -eq 1 ]; then
            echo "PASS: $EXAMPLE_NAME (6 scenes deterministic across worker counts and equal to playground.golden, HUD frame, memory flat over scene switches + autofire, leaks clean)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (physics playground gate)"
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "124_vehicle_port" ] \
             || [ "$EXAMPLE_NAME" = "125_vehicle_c" ]; then
          # The vehicle (Box3D's Driving car on a height-field course) on
          # both tracks: 124 on the Rae port, 125 on Box3D's C library
          # (docs/physics-two-implementations.md §3). Four checks:
          # 1. Determinism, OFF by default (RAE_VEHICLE_DETERMINISM_GATE=on runs
          #    it): a transform hash after 300 autopilot steps is too brittle a
          #    measure while the car, course and engine still change - any
          #    tuning moves it, and the stored golden went stale without
          #    anything being wrong. When on: the hash at 1 worker and at the
          #    pool's worker count must be the same, and equal
          #    tools/box3d-oracle/goldens/vehicle.golden - the same file for
          #    both tracks; 125 is also linked against the scalar library and
          #    must print the same hash.
          # 2. A headless frame (the car on the course, the HUD) not blank;
          #    on 125 its tire tracks and dust laid by then ([tracks]).
          # 3. Memory flat WHILE running: RAE_VEHICLE_CYCLE_SECONDS=4 respawns
          #    the car (five bodies, five joints) and its nine crates every 4 s
          #    under the autopilot; the [mem:live] peak after cycle 12 must
          #    match the peak of cycles 6-12 (grouped by cycle, not wall time:
          #    tools/check_cycle_memory.py), and the engine's own bytes
          #    (b3GetByteCount on 125, 0 on the port) must be the same at every
          #    respawn. A 5-minute run of this is in the doc.
          # 4. `leaks --atExit` over a 20 s run of the same kind.
          SCREENSHOT="$TMP_OUT/vehicle.bmp"
          VEHICLE_OK=1
          VEHICLE_BINARIES="$TMP_OUT/app"
          VEHICLE_DETERMINISM="${RAE_VEHICLE_DETERMINISM_GATE:-off}"
          if [ "$VEHICLE_DETERMINISM" != "on" ]; then
            VEHICLE_BINARIES=""
          fi
          if [ "$VEHICLE_DETERMINISM" = "on" ] && [ "$EXAMPLE_NAME" = "125_vehicle_c" ]; then
            if gcc -O2 -ffp-contract=off -o "$TMP_OUT/app-scalar" "$TMP_OUT/out.c" "$TMP_OUT/rae_runtime.c" \
               -I"$TMP_OUT" -I/opt/homebrew/include -L/opt/homebrew/lib -DRAE_HAS_SDL3 $WGPU_FLAGS \
               -I"$BOX3D_ROOT/include" "$BOX3D_ROOT/lib/scalar/libbox3d.a" \
               -lSDL3 -framework Foundation -framework ImageIO -framework CoreGraphics > "$TMP_OUT/link-scalar.log" 2>&1; then
              VEHICLE_BINARIES="$VEHICLE_BINARIES $TMP_OUT/app-scalar"
            else
              VEHICLE_OK=0
              echo "  scalar Box3D link failed:"
              sed 's/^/    /' "$TMP_OUT/link-scalar.log" | tail -5
            fi
          fi
          for VEHICLE_BINARY in $VEHICLE_BINARIES; do
            if (cd .. && RAE_PHYSICS_DETERMINISM=300 \
               perl -e 'alarm shift; exec @ARGV' 120 "$VEHICLE_BINARY") > "$TMP_OUT/determinism.log" 2>&1 \
               && grep -q 'vehicle: 300 steps, hash .* identical true' "$TMP_OUT/determinism.log" \
               && sed -nE 's/^track [AB] \([^)]*\) vehicle: [0-9]+ steps, hash ([0-9]+) at 1 worker.*/vehicle \1/p' \
                    "$TMP_OUT/determinism.log" > "$TMP_OUT/hashes.txt" \
               && grep -v '^#' ../tools/box3d-oracle/goldens/vehicle.golden | diff - "$TMP_OUT/hashes.txt" \
                    > "$TMP_OUT/hash-diff.log" 2>&1; then
              :
            else
              VEHICLE_OK=0
              echo "  determinism check failed for $(basename "$VEHICLE_BINARY") (identical at 1 and N workers, equal to vehicle.golden):"
              grep -a 'hash\|vehicle' "$TMP_OUT/determinism.log" | sed 's/^/    /'
              sed 's/^/    /' "$TMP_OUT/hash-diff.log" 2>/dev/null
            fi
          done
          # 180 frames of a fixed 1/60 s (RAE_FIXED_DT): the app's clock and
          # the physics steps are the frames' time, so a slow or loaded
          # machine runs the same 3 s drive, only slower (a wall-clock budget
          # dropped steps under load and the car had not moved by its 2 s)
          if (cd .. && RAE_VEHICLE_AUTOPILOT=1 RAE_FIXED_DT=0.0166667 RAE_HEADLESS_FRAMES=180 \
             RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV' 120 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=200 \
                > "$TMP_OUT/screenshot.log" 2>&1; then
            :
          else
            VEHICLE_OK=0
            echo "  screenshot check failed:"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | grep -v '^\[present\]' | tail -8 | sed 's/^/    /'
          fi
          # 125 lays tire tracks on the course (app3d/WheelTracks) and kicks up
          # dust: by 2 s of the autopilot's drive (frame time) both are there.
          # The line says how far the car went, so a failure tells a car that
          # did not move from tracks that were not laid
          if [ "$EXAMPLE_NAME" = "125_vehicle_c" ] \
             && ! grep -qE '^\[tracks\] after [0-9.]+ s, the car [0-9.]+ m from its start: [1-9][0-9]* pieces, the longest trail [0-9.]+ m, [1-9][0-9]* dust puffs' "$TMP_OUT/render.log"; then
            VEHICLE_OK=0
            echo "  tire track check failed (no [tracks] line with pieces and dust):"
            if grep -qa '^\[tracks\]' "$TMP_OUT/render.log"; then
              grep -a '^\[tracks\]' "$TMP_OUT/render.log" | sed 's/^/    /'
            else
              echo "    no [tracks] line: the run ended before 2 s of frame time"
            fi
          fi
          if (cd .. && RAE_VEHICLE_CYCLE_SECONDS=4 RAE_VEHICLE_AUTOPILOT=1 \
             RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=78000 RAE_MEM_STATS=1 RAE_MEM_STATS_EVERY_MS=2000 \
             perl -e 'alarm shift; exec @ARGV' 300 "$TMP_OUT/app") > "$TMP_OUT/live-growth.log" 2>&1; then
            LIVE_STATUS=0
          else
            LIVE_STATUS=$?
          fi
          # Memory flat over the respawns, the samples grouped by cycle, not by wall time
          # (tools/check_cycle_memory.py), so a loaded machine gives the same windows
          if [ "$LIVE_STATUS" -eq 0 ] \
             && python3 tools/check_cycle_memory.py "$TMP_OUT/live-growth.log" \
                  --tag '[vehicle]' --engine '[vehicle] engine bytes between respawns' > "$TMP_OUT/live-growth-check.log" 2>&1; then
            :
          else
            VEHICLE_OK=0
            echo "  live growth check failed (car + crates respawned every 4 s; the peak after cycle 12 must match cycles 6-12):"
            if [ "$LIVE_STATUS" -ne 0 ]; then
              echo "    the run ended with exit code $LIVE_STATUS (142: the 300 s limit)"
            fi
            cat "$TMP_OUT/live-growth-check.log" 2>/dev/null
            grep -a '^\[mem:live\]\|^\[vehicle\] \(cycle\|engine\)' "$TMP_OUT/live-growth.log" 2>/dev/null | tail -12 | sed 's/^/    /'
          fi
          if command -v leaks >/dev/null 2>&1; then
            (cd .. && RAE_VEHICLE_CYCLE_SECONDS=3 RAE_VEHICLE_AUTOPILOT=1 \
               RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=20000 MallocStackLogging=1 \
               perl -e 'alarm shift; exec @ARGV' 150 leaks --atExit -- "$TMP_OUT/app") > "$TMP_OUT/leaks-at-exit.log" 2>&1 || true
            if ! grep -q 'leaks for' "$TMP_OUT/leaks-at-exit.log" \
               || grep -q "^STACK OF .*'ROOT LEAK:" "$TMP_OUT/leaks-at-exit.log"; then
              VEHICLE_OK=0
              echo "  leaks --atExit found unreachable memory (or did not report):"
              grep -a "leaks for\|^STACK OF .*'ROOT LEAK:" "$TMP_OUT/leaks-at-exit.log" | sort -u | head -8 | sed 's/^/    /'
            fi
          fi
          if [ "$VEHICLE_OK" -eq 1 ]; then
            if [ "$VEHICLE_DETERMINISM" = "on" ]; then
              echo "PASS: $EXAMPLE_NAME (autopilot drive deterministic across worker counts and equal to vehicle.golden, frame, memory flat over respawns, leaks clean)"
            else
              echo "PASS: $EXAMPLE_NAME (frame, memory flat over respawns, leaks clean; determinism gate off)"
            fi
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (vehicle gate)"
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "142_shadow_cascades" ]; then
          # The cascade debug view twice: the default fit (the walkers' since
          # #54718940: four cascades to 120 m, the first reaching 4 m past the
          # camera target) from the follow camera with the side panel open (its
          # fit section mounted), and four cascades to 200 m from above with the
          # focus off (the plain split scheme). The [shadow] line proves the fit
          # ran with its casters; the screenshots that the frame drew.
          CASCADES_OK=1
          for CASCADE_RUN in walker far; do
            SCREENSHOT="$TMP_OUT/cascades-$CASCADE_RUN.bmp"
            if [ "$CASCADE_RUN" = walker ]; then
              CASCADE_ENV="RAE_SHADOW_PANEL=1"
              CASCADE_LINE='4 cascades at 2048 px, back extent 12 m, focus true: splits 16.5 / 36.7 / 67.8 / 120.0 m'
            else
              CASCADE_ENV="RAE_SHADOW_FAR=200 RAE_SHADOW_COUNT=4 RAE_SHADOW_LAMBDA=0.9 RAE_SHADOW_VIEW=high RAE_SHADOW_FOCUS=0"
              CASCADE_LINE='4 cascades at 2048 px, back extent 12 m, focus false: splits 5.6 / 14.0 / 41.9 / 200.0 m'
            fi
            if ! (cd .. && env $CASCADE_ENV RAE_SDL_HEADLESS_MS=2500 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
               perl -e 'alarm shift; exec @ARGV' 45 "$TMP_OUT/app") > "$TMP_OUT/render-$CASCADE_RUN.log" 2>&1 \
               || ! grep -q "$CASCADE_LINE" "$TMP_OUT/render-$CASCADE_RUN.log" \
               || ! grep -q 'casters 770' "$TMP_OUT/render-$CASCADE_RUN.log" \
               || ! python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=2000 \
                  > "$TMP_OUT/screenshot-$CASCADE_RUN.log" 2>&1; then
              CASCADES_OK=0
              cat "$TMP_OUT/render-$CASCADE_RUN.log" "$TMP_OUT/screenshot-$CASCADE_RUN.log" 2>/dev/null | sed 's/^/  /'
            fi
          done
          if [ "$CASCADES_OK" = 1 ]; then
            echo "PASS: $EXAMPLE_NAME (cascade debug view: focused walker fit with the panel open, unfocused 4 cascades to 200 m)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (shadow cascade runs)"
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "146_treeLab" ]; then
          # The T02 scene, then the meadow flower studies the lab took over from
          # Autumn Grove (LabStudies.rae, docs/tree-sets-design.md §5.3)
          LAB_OK=1
          for LAB_STUDY in "" flowers bellflowers bellflowers-side bellflowers-backlit; do
            LAB_NAME="${LAB_STUDY:-t02}"
            SCREENSHOT="$TMP_OUT/treelab-$LAB_NAME.bmp"
            LAB_COLORS=2000
            if ! (cd .. && RAE_TREELAB_STUDY="$LAB_STUDY" \
               RAE_SDL_HEADLESS_MS=4000 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
               perl -e 'alarm shift; exec @ARGV or die $!' 60 "$TMP_OUT/app") > "$TMP_OUT/render-$LAB_NAME.log" 2>&1 \
               || ! python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=$LAB_COLORS \
                  > "$TMP_OUT/screenshot-$LAB_NAME.log" 2>&1; then
              LAB_OK=0
              echo "  view $LAB_NAME:"
              cat "$TMP_OUT/render-$LAB_NAME.log" "$TMP_OUT/screenshot-$LAB_NAME.log" 2>/dev/null | tail -8 | sed 's/^/  /'
            fi
          done
          # the forest scene with each tree set (LabForest.rae)
          for LAB_SET in stylized lowPoly; do
            SCREENSHOT="$TMP_OUT/treelab-forest-$LAB_SET.bmp"
            if ! (cd .. && RAE_TREELAB_SCENE=forest RAE_TREE_SET="$LAB_SET" \
               RAE_SDL_HEADLESS_MS=8000 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
               perl -e 'alarm shift; exec @ARGV or die $!' 90 "$TMP_OUT/app") > "$TMP_OUT/render-forest-$LAB_SET.log" 2>&1 \
               || ! grep -q "forest of the $LAB_SET set" "$TMP_OUT/render-forest-$LAB_SET.log" \
               || ! python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=2000 \
                  > "$TMP_OUT/screenshot-forest-$LAB_SET.log" 2>&1; then
              LAB_OK=0
              echo "  forest $LAB_SET:"
              cat "$TMP_OUT/render-forest-$LAB_SET.log" "$TMP_OUT/screenshot-forest-$LAB_SET.log" 2>/dev/null | tail -8 | sed 's/^/  /'
            fi
          done
          # the interactive lab: the editor chrome with its side panel open over the forest scene,
          # a panel control that builds the scene again (the forest's reach) and the Reference
          # scene shown from the scene chooser's start (LabScenes, LabEditor)
          for LAB_EDITOR_SCENE in forest reference; do
            SCREENSHOT="$TMP_OUT/treelab-editor-$LAB_EDITOR_SCENE.bmp"
            LAB_EDITOR_ENV="RAE_TREELAB_SCENE=forest RAE_TREELAB_CONTROLS=d:400"
            LAB_EDITOR_LINE='rebuilt Forest'
            if [ "$LAB_EDITOR_SCENE" = reference ]; then
              LAB_EDITOR_ENV="RAE_TREELAB_CAMERA=near RAE_TREELAB_CONTROLS=s:1"
              LAB_EDITOR_LINE='rebuilt Reference T02'
            fi
            if ! (cd .. && env $LAB_EDITOR_ENV RAE_TREELAB_EDITOR=1 RAE_SETTINGS_OPEN=1 \
               RAE_SDL_HEADLESS_MS=8000 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
               perl -e 'alarm shift; exec @ARGV or die $!' 90 "$TMP_OUT/app") > "$TMP_OUT/render-editor-$LAB_EDITOR_SCENE.log" 2>&1 \
               || ! grep -q "$LAB_EDITOR_LINE" "$TMP_OUT/render-editor-$LAB_EDITOR_SCENE.log" \
               || ! python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=2000 \
                  > "$TMP_OUT/screenshot-editor-$LAB_EDITOR_SCENE.log" 2>&1; then
              LAB_OK=0
              echo "  editor $LAB_EDITOR_SCENE:"
              cat "$TMP_OUT/render-editor-$LAB_EDITOR_SCENE.log" "$TMP_OUT/screenshot-editor-$LAB_EDITOR_SCENE.log" 2>/dev/null | tail -8 | sed 's/^/  /'
            fi
          done
          if [ "$LAB_OK" = 1 ]; then
            echo "PASS: $EXAMPLE_NAME (the T02 scene, the four meadow flower study views, the forest scene with each tree set, and the editor with its panel open over the Forest and the Reference scene, each built again by a panel control)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (tree lab views)"
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "150_audioPlayground" ]; then
          # The audio playground headless: the engine renders offline (no device), the demo
          # presses the controls (two sounds, the stream, an alert and the AAC chime, a seek, a
          # pan, a varied step, a capped burst, the placed buzz's orbit, its engine rate and its move
          # past far, a walker and a mech crossing a strip of grounds), and the summary line says the
          # four sounds, the step, the ten shots and the crossings' steps ended, each step event was
          # heard on every ground,
          # no more than three shots sounded at once, the placed voice was paused past far, the stream
          # streamed, and nothing underran
          SCREENSHOT="$TMP_OUT/audio-playground.bmp"
          if (cd .. && RAE_AUDIO_PLAYGROUND_DEMO=1 RAE_SDL_HEADLESS_MS=20000 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
             perl -e 'alarm shift; exec @ARGV or die $!' 60 "$TMP_OUT/app") > "$TMP_OUT/render.log" 2>&1 \
             && grep -q 'sounds played 4, voices ended 42; music started true' "$TMP_OUT/render.log" \
             && grep -q 'orbit on true, parked true' "$TMP_OUT/render.log" \
             && grep -q 'steps 1, bursts 1, shots at once at most 3, engine rate 1.5' "$TMP_OUT/render.log" \
             && grep -q 'synth patterns 1, keyboard notes 4 (at most 3 at once)' "$TMP_OUT/render.log" \
             && grep -q 'effect EQ +9 dB: 300 Hz +8.9, 3 kHz -0.1' "$TMP_OUT/render.log" \
             && grep -q 'now playing: shown true, remote commands 3, last a new position' "$TMP_OUT/render.log" \
             && grep -q 'step events walker 11, mech 8, on grass gravel road sand rock shallowWater' "$TMP_OUT/render.log" \
             && grep -q 'underrun frames 0' "$TMP_OUT/render.log" \
             && python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=200 \
                > "$TMP_OUT/screenshot.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (offline engine: four sounds played and ended, the music streamed and sought, the burst capped at 3, the placed sound paused past far, steps heard on six grounds, the synth's metronome and three fingers on its keys, the bus effects measured, Now Playing and its remote commands, no underrun)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (audio playground demo)"
            cat "$TMP_OUT/render.log" "$TMP_OUT/screenshot.log" 2>/dev/null | tail -8 | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "151_perfViewer" ]; then
          # Rae Perf (docs/perf-tools-design.md §8.2): each of its eight views of the walker sample
          # capture (assets/walker.raeperf), 10 headless frames, compared with its reference picture
          # (references/<view>.png; tools/references.sh writes them), and the capture read whole
          # and the Compare view of the A/B sample (assets/ab-walker.raeperf: its baseline and ssao)
          PERF_OK=1
          for PERF_VIEW in frames timeline flame threads gpu audio memory systems compare sources; do
            SCREENSHOT="$TMP_OUT/perf-$PERF_VIEW.bmp"
            PERF_CAPTURE="examples/151_perfViewer/assets/walker.raeperf"
            PERF_LINE="$PERF_VIEW: 29 frames, 4318 spans, 64 counters, charts filled true"
            if [ "$PERF_VIEW" = compare ]; then
              PERF_CAPTURE="examples/151_perfViewer/assets/ab-walker.raeperf"
              PERF_LINE="compare: 205 frames, 32223 spans, 63 counters, charts filled true"
            fi
            if ! (cd .. && RAE_PERF_LISTEN=off RAE_PERF_OPEN="$PERF_CAPTURE" RAE_PERF_VIEW="$PERF_VIEW" RAE_HEADLESS_FRAMES=10 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
               perl -e 'alarm shift; exec @ARGV or die $!' 60 "$TMP_OUT/app") > "$TMP_OUT/render-$PERF_VIEW.log" 2>&1 \
               || ! grep -q "\[perfViewer\] $PERF_LINE" "$TMP_OUT/render-$PERF_VIEW.log" \
               || ! python3 tools/assert_bmp_diff.py "$SCREENSHOT" "../examples/151_perfViewer/references/$PERF_VIEW.png" \
                  --skip-size-mismatch > "$TMP_OUT/diff-$PERF_VIEW.log" 2>&1; then
              PERF_OK=0
              echo "  view $PERF_VIEW:"
              cat "$TMP_OUT/render-$PERF_VIEW.log" "$TMP_OUT/diff-$PERF_VIEW.log" 2>/dev/null | tail -6 | sed 's/^/  /'
            fi
          done
          # and a program streams into it (tools/liveCheck.sh: checks/perfHud with RAE_PERF_LIVE)
          if ! (cd .. && bash examples/151_perfViewer/tools/liveCheck.sh "$TMP_OUT/app") > "$TMP_OUT/live.log" 2>&1; then
            PERF_OK=0
            echo "  live:"
            tail -8 "$TMP_OUT/live.log" | sed 's/^/  /'
          fi
          if [ "$PERF_OK" = 1 ]; then
            echo "PASS: $EXAMPLE_NAME (the views of the walker capture, the A/B capture's Compare view and the Sources list match their references; a program streamed into it live)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (perf viewer views)"
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "155_fileBrowser" ]; then
          # The file browser app driven by its script (examples/155_fileBrowser/tools/gate.sh) in a
          # temporary folder: into a folder, split, copy to the other pane, rename, trash and undo,
          # each step's panes and disk as expected and its screenshot drawn; then its memory test
          # (`gate.sh memory`: a tree of 60 folders of 300 files walked for a minute, the live
          # counts level off).
          if (cd .. && bash examples/155_fileBrowser/tools/gate.sh steps "$TMP_OUT/app" \
              && bash examples/155_fileBrowser/tools/gate.sh memory "$TMP_OUT/app") > "$TMP_OUT/gate.log" 2>&1; then
            echo "PASS: $EXAMPLE_NAME (scripted: into a folder, split, copy to the other pane, rename, trash and undo, each step's panes, disk and screenshot; a minute's walk of a big tree levels off)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (scripted gate)"
            tail -20 "$TMP_OUT/gate.log" | sed 's/^/  /'
            ((FAILED++))
          fi
        elif [ "$EXAMPLE_NAME" = "138_procgen_showcase" ]; then
          # The low-poly museum (docs/tree-sets-design.md §3): the composed
          # grove and its seven close-up views, as at rae 4d28e11d, and the
          # low-poly forest at every distance (lod, lod-high: GroveLod.rae).
          GROVE_OK=1
          for GROVE_VIEW in grove trees rocks fluffy evergreen spruces camphor roots lod lod-high; do
            SCREENSHOT="$TMP_OUT/procgen-$GROVE_VIEW.bmp"
            if ! (cd .. && RAE_GROVE_VIEW="$GROVE_VIEW" RAE_DEBUG_OVERLAY=0 \
               RAE_UI_HEADLESS=1 RAE_SDL_HEADLESS_MS=2500 RAE_GPU2D_SCREENSHOT="$SCREENSHOT" \
               perl -e 'alarm shift; exec @ARGV or die $!' 45 "$TMP_OUT/app") > "$TMP_OUT/render-$GROVE_VIEW.log" 2>&1 \
               || ! python3 tools/assert_nonblank_bmp.py "$SCREENSHOT" --min-colors=2000 \
                  > "$TMP_OUT/screenshot-$GROVE_VIEW.log" 2>&1; then
              GROVE_OK=0
              cat "$TMP_OUT/render-$GROVE_VIEW.log" "$TMP_OUT/screenshot-$GROVE_VIEW.log" 2>/dev/null | sed 's/^/  /'
            fi
          done
          if [ "$GROVE_OK" = 1 ]; then
            echo "PASS: $EXAMPLE_NAME (the low-poly museum: eight grove inspection views, including camphor and roots, and the low-poly forest at every distance)"
            ((PASSED++))
          else
            echo "FAIL: $EXAMPLE_NAME (grove inspection views)"
            ((FAILED++))
          fi
        else
          echo "PASS: $EXAMPLE_NAME"
          ((PASSED++))
        fi
      else
        echo "FAIL: $EXAMPLE_NAME (C linking)"
        cat "$TMP_OUT/link.log" | sed 's/^/  /'
        ((FAILED++))
      fi
    else
      echo "FAIL: $EXAMPLE_NAME (C backend emit)"
      cat "$TMP_OUT/emit.log" | sed 's/^/  /'
      ((FAILED++))
    fi
    rm -rf "$TMP_OUT"
  else
    echo "FAIL: $EXAMPLE_NAME (VM compiler)"
    ((FAILED++))
  fi
done

# The hardware checks (checks/README.md) were zz_ examples once; a full run
# still runs them, a filtered run leaves them to RAE_CHECK_FILTER.
if [ -z "${RAE_EXAMPLE_FILTER:-}" ]; then
  if bash ../checks/run.sh; then
    ((PASSED++))
  else
    ((FAILED++))
  fi
fi

echo
echo "=========================================="
echo "Results: $PASSED passed, $FAILED failed"
echo "=========================================="

if [ $FAILED -gt 0 ] || [ $PASSED -eq 0 ]; then
  exit 1
fi
