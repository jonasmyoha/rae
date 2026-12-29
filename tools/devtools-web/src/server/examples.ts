import { spawn } from "node:child_process";
import { readdir, readFile, stat, writeFile } from "node:fs/promises";
import { createHash } from "node:crypto";
import path from "node:path";
import type {
  ExampleActionDescriptor,
  ExampleDescriptor,
  ExampleFileDescriptor,
  ExampleFileKind,
  StressInfo
} from "../shared/types";

/** Extension → viewer kind. Anything in `TEXT_EXTENSIONS` is fetched
 * as UTF-8 and rendered with `highlightRae` (most types degrade
 * gracefully to plain monospace). Image and font lists drive the
 * inline image viewer and the "download asset" fallback. Anything
 * not in any of these lists is considered out-of-scope and silently
 * filtered out of the listing — keeps caches, `.DS_Store`, etc. out. */
const TEXT_EXTENSIONS = new Set([
  ".rae",
  ".raescene",
  ".md",
  ".raepack",
  ".json",
  ".txt",
  ".toml",
  ".yaml",
  ".yml",
  ".glsl",
  ".frag",
  ".vert",
  ".sh"
]);

const IMAGE_EXTENSIONS = new Set([
  ".png",
  ".jpg",
  ".jpeg",
  ".gif",
  ".webp",
  ".bmp",
  ".svg"
]);

const FONT_EXTENSIONS = new Set([".otf", ".ttf", ".woff", ".woff2"]);

function classifyExtension(ext: string): ExampleFileKind | null {
  if (TEXT_EXTENSIONS.has(ext)) return "text";
  if (IMAGE_EXTENSIONS.has(ext)) return "image";
  if (FONT_EXTENSIONS.has(ext)) return "font";
  return null;
}

const IMAGE_CONTENT_TYPE: Record<string, string> = {
  ".png": "image/png",
  ".jpg": "image/jpeg",
  ".jpeg": "image/jpeg",
  ".gif": "image/gif",
  ".webp": "image/webp",
  ".bmp": "image/bmp",
  ".svg": "image/svg+xml"
};

const FONT_CONTENT_TYPE: Record<string, string> = {
  ".otf": "font/otf",
  ".ttf": "font/ttf",
  ".woff": "font/woff",
  ".woff2": "font/woff2"
};

export function contentTypeForAsset(relativePath: string): string {
  const ext = path.extname(relativePath).toLowerCase();
  return (
    IMAGE_CONTENT_TYPE[ext] ?? FONT_CONTENT_TYPE[ext] ?? "application/octet-stream"
  );
}

type ExampleMetadata = {
  name?: string;
  entry?: string;
  description?: string;
  supportedTargets?: string[];
  defaultTargetId?: string;
  actions?: ExampleActionMetadata[];
  hidden?: boolean;
  category?: string;
  // Examples that render a framebuffer (RGB bytes to stdout) can declare its
  // size; the WASM target then shows it on a canvas instead of dumping bytes
  // to the terminal.
  display?: { width: number; height: number };
  wasmRealThreads?: boolean;
  wasmWebApp?: boolean;
  /** .raepack `featured: "true"`. Puts the example in the Featured tab AS WELL
   * AS its own category -- it is a flag, not a category, precisely so an
   * example does not have to leave 3D Renderer to be featured. */
  featured?: boolean;
  webgpu?: boolean;
  stress?: StressInfo;
};

type ExampleActionMetadata = {
  id?: string;
  label?: string;
  description?: string;
  command?: string;
  targetId?: string;
};

type RaePackSource = {
  path: string;
  emit: string;
};

type RaePackTarget = {
  id: string;
  label: string;
  entry: string;
  sources: RaePackSource[];
};

type RaePackJson = {
  name: string;
  format: string;
  version: number;
  defaultTarget: string;
  targets: RaePackTarget[];
};

type ExamplePackInfo = {
  entry?: string;
  supportedTargets?: string[];
  defaultTargetId?: string;
  targetEntries?: Record<string, string>;
};

type RaePackFiles = {
  path: string;
  metadata: ExampleMetadata | null;
  packInfo: ExamplePackInfo | null;
};

const ACTION_REGISTRY = new Map<string, ExampleActionMetadata[]>();
type ExampleDownloads = Array<{
  profile: string;
  version: string;
  builds: Array<{
    name: string;
    path: string;
    files: Array<{ name: string; size: number; hash: string }>;
  }>;
}>;

function applyExampleOrdering(examples: ExampleDescriptor[]): ExampleDescriptor[] {
  const decorated = examples.map((example) => {
    // Try to extract number from folder name (e.g., "01_hello" -> 1)
    const folderNumMatch = example.id.match(/^(\d+)_/);
    const folderNum = folderNumMatch ? parseInt(folderNumMatch[1], 10) : null;
    
    const order = folderNum ?? 999;
    return { example, order };
  });

  decorated.sort((a, b) => a.order - b.order || a.example.id.localeCompare(b.example.id));
  
  return decorated.map((item) => item.example);
}

// Screenshots live in rae/docs/screenshots (a sibling of examples/), named by
// example id: `<id>.png` is the list thumbnail, `<id>.2.png`, `<id>.3.png` … are
// extra shots shown only in the detail view. Served by the /example-screenshot
// route in main.ts.
async function screenshotsForExamples(
  root: string,
  examples: ExampleDescriptor[]
): Promise<void> {
  const dir = path.join(path.dirname(root), "docs", "screenshots");
  const files = await safeReadDir(dir);
  const names = new Set(files.filter((entry) => entry.isFile()).map((entry) => entry.name));
  const urlFor = (file: string) => `/example-screenshot/${encodeURIComponent(file)}`;
  for (const example of examples) {
    const shots: string[] = [];
    const primary = `${example.id}.png`;
    if (names.has(primary)) shots.push(primary);
    for (let n = 2; n <= 9; n++) {
      const extra = `${example.id}.${n}.png`;
      if (names.has(extra)) shots.push(extra);
    }
    if (shots.length) {
      example.thumbnail = urlFor(shots[0]);
      example.screenshots = shots.map(urlFor);
    }
  }
}

export async function listExamples(
  root: string,
  compilerBinPath: string
): Promise<ExampleDescriptor[]> {
  ACTION_REGISTRY.clear();
  return scanExampleRoot(root, compilerBinPath, "", "examples");
}

/** The stress cases (docs/stress-tests.md): the same scan over the stress
 * root, with every path written relative to the EXAMPLES root
 * (`../stress/<id>/…`) so the source viewer, the asset reader and the runner
 * — all of which resolve against that root — need no second code path. The
 * action registry is left alone: listExamples owns it. */
export async function listStressCases(
  stressRoot: string,
  examplesRoot: string,
  compilerBinPath: string
): Promise<ExampleDescriptor[]> {
  const relative = path.relative(examplesRoot, stressRoot).split(path.sep).join(path.posix.sep);
  return scanExampleRoot(stressRoot, compilerBinPath, relative + "/", "stress");
}

/** The hardware checks (checks/README.md): the same scan over the checks
 * root, paths relative to the examples root (`../checks/<id>/…`) as for the
 * stress cases. */
export async function listCheckCases(
  checksRoot: string,
  examplesRoot: string,
  compilerBinPath: string
): Promise<ExampleDescriptor[]> {
  const relative = path.relative(examplesRoot, checksRoot).split(path.sep).join(path.posix.sep);
  return scanExampleRoot(checksRoot, compilerBinPath, relative + "/", "checks");
}

async function scanExampleRoot(
  root: string,
  compilerBinPath: string,
  pathPrefix: string,
  origin: "examples" | "stress" | "checks"
): Promise<ExampleDescriptor[]> {
  const entries = await safeReadDir(root);
  const examples: ExampleDescriptor[] = [];

  for (const entry of entries) {
    if (entry.name.startsWith(".")) continue;
    if (entry.name === "legacy") continue; // Skip legacy folder
    // A stress case is a numbered folder; the README and run.sh are not cases.
    if (origin === "stress" && !(entry.isDirectory() && /^\d/.test(entry.name))) continue;
    // A check is a folder; the README and run.sh are not checks.
    if (origin === "checks" && !entry.isDirectory()) continue;
    const relativePath = pathPrefix + entry.name;
    const fullPath = path.join(root, entry.name);

    if (entry.isFile() && entry.name.endsWith(".rae")) {
      const single = makeSingleFileExample(relativePath);
      single.absolutePath = fullPath;
      single.origin = origin;
      examples.push(single);
      continue;
    }

    if (entry.isDirectory()) {
      const packFiles = await readExamplePackFiles(fullPath, relativePath, compilerBinPath);
      const metadata = packFiles?.metadata ?? null;
      const files = await collectExampleFiles(fullPath, relativePath);
      if (!files.length) continue;
      const packInfo = packFiles?.packInfo ?? null;
      const entryFile =
        packInfo?.entry ?? resolveEntryFile(files, metadata?.entry, relativePath);
      const normalizedActions = normalizeExampleActions(relativePath, metadata?.actions);
      if (normalizedActions.length) {
        ACTION_REGISTRY.set(relativePath, normalizedActions);
      }
      // lib/ is the compiler's module root, a sibling of examples/ -- the
      // same place `import ui/theme` resolves against.
      const wasmCapability = await detectWasmCapability(
        fullPath,
        path.join(path.dirname(root), "lib")
      );
      const descriptor = makeMultiFileExample(
        relativePath,
        entryFile,
        files,
        metadata,
        packInfo,
        wasmCapability
      );
      descriptor.absolutePath = fullPath;
      descriptor.origin = origin;
      if (metadata?.stress) descriptor.stress = metadata.stress;
      if (normalizedActions.length) {
        descriptor.actions = normalizedActions.map((action) => ({
          id: action.id!,
          label: action.label ?? action.id!,
          description: action.description,
          targetId: action.targetId
        }));
      }
      examples.push(descriptor);
    }
  }

  await screenshotsForExamples(root, examples);
  return applyExampleOrdering(examples);
}

function makeSingleFileExample(relativePath: string): ExampleDescriptor {
  return {
    id: relativePath.replace(/\.rae$/, ""),
    name: relativePath.replace(/\.rae$/, ""),
    entry: relativePath,
    files: [
      { path: relativePath, name: relativePath, kind: "text" }
    ] satisfies ExampleFileDescriptor[]
  };
}

/** Can this example be built for WASM, and which WASM does it need?
 *
 * The compiler refuses a browser WASM build when `raylib` is anywhere in the
 * resolved module graph, so that is the question answered here -- by walking
 * the example's own imports into lib/ and following them, the same closure the
 * compiler resolves. A shallower check (does this directory mention raylib)
 * gets both directions wrong: it misses raylib reached through a lib module,
 * and it trips over the word in a comment.
 *
 * Validated against reality rather than reasoning: every example was actually
 * built to wasm, and this agrees with all 65 outcomes -- the 12 raylib ones
 * fail, the other 53 build. Getting there caught a real miss, `import "raylib"`
 * in its quoted form, which would have put a WASM button on an example that
 * cannot build (18_complex_json).
 *
 * `needsBrowser` separates the two WASM paths. A headless example runs in the
 * page's WASI viewer and prints; one that draws through gpu2d/gpu3d needs the
 * SDL3 + WebGPU browser bundle, and offering it the headless viewer would be a
 * button that runs and shows nothing.
 */
const RAE_IMPORT_RE = /^\s*(?:import|open)\s+"?([A-Za-z0-9_/]+)"?/;

async function readRaeImports(file: string): Promise<string[]> {
  let src: string;
  try {
    src = await readFile(file, "utf8");
  } catch {
    return [];
  }
  const names: string[] = [];
  for (const line of src.split("\n")) {
    const match = RAE_IMPORT_RE.exec(line);
    if (match) names.push(match[1]!);
  }
  return names;
}

async function detectWasmCapability(
  exampleDir: string,
  libDir: string
): Promise<{ canWasm: boolean; needsBrowser: boolean }> {
  const seen = new Set<string>();
  const queue: string[] = [];
  let needsBrowser = false;
  try {
    for (const entry of await readdir(exampleDir)) {
      if (entry.endsWith(".rae")) queue.push(path.join(exampleDir, entry));
    }
  } catch {
    return { canWasm: false, needsBrowser: false };
  }
  while (queue.length) {
    const file = queue.pop()!;
    if (seen.has(file)) continue;
    seen.add(file);
    for (const name of await readRaeImports(file)) {
      if (name === "raylib") return { canWasm: false, needsBrowser: false };
      if (name === "gpu2d" || name === "gpu3d") needsBrowser = true;
      const resolved = path.join(libDir, `${name}.rae`);
      if (!seen.has(resolved)) queue.push(resolved);
    }
  }
  return { canWasm: true, needsBrowser };
}

function makeMultiFileExample(
  idPath: string,
  entry: string,
  files: ExampleFileDescriptor[],
  metadata: ExampleMetadata | null,
  packInfo: ExamplePackInfo | null,
  wasmCapability: { canWasm: boolean; needsBrowser: boolean }
): ExampleDescriptor {
  const declaredTargets = packInfo?.supportedTargets
    ?? (Array.isArray(metadata?.supportedTargets)
      ? metadata!.supportedTargets.filter((value): value is string => typeof value === "string")
      : undefined);
  // WASM is OFFERED, not declared. Almost every example that can build for
  // wasm never said so in a pack -- most have no pack at all, by design -- so
  // requiring the declaration meant the option existed for six examples and
  // was invisible for the other forty-seven that support it just as well.
  //
  // A drawing example is only offered it when its pack also sets wasmWebApp,
  // because that flag is what routes the run to the SDL3 + WebGPU browser
  // bundle. Without it the click would reach the headless WASI viewer, which
  // for a windowed app renders nothing at all.
  //
  // An example that declares live and nothing else is exempt. No example does
  // any more -- 23_code_hot_reload was the last, and it was deleted with the
  // Live deprecation -- but the rule outlives it: a live-only example is one
  // that exists to demonstrate the VM, so offering it WASM would offer to run
  // the one thing it cannot show.
  const liveOnly =
    declaredTargets !== undefined
    && declaredTargets.length > 0
    && declaredTargets.every((id) => id === "live");
  const offersWasm =
    wasmCapability.canWasm
    && !liveOnly
    && (!wasmCapability.needsBrowser || metadata?.wasmWebApp === true);
  const supportedTargets = (() => {
    const base = declaredTargets ? [...declaredTargets] : ["compiled"];
    if (offersWasm && !base.includes("wasm")) base.push("wasm");
    // iOS is the native (Compiled) path retargeted to a connected device
    // (#520) — available wherever a compiled build is.
    if (base.includes("compiled") && !base.includes("ios")) base.push("ios");
    // Profiler variant of the iOS path (#527): same build, captures a frame
    // trace and pulls it back.
    if (base.includes("ios") && !base.includes("ios-profiler")) base.push("ios-profiler");
    return base;
  })();
  const defaultTargetId =
    packInfo?.defaultTargetId
    ?? (typeof metadata?.defaultTargetId === "string" ? metadata.defaultTargetId : undefined);
  // The id is the folder name; a stress case's path carries a `../stress/`
  // prefix that must not leak into it (screenshots, actions, the URL).
  const id = path.posix.basename(idPath);
  const descriptor: ExampleDescriptor = {
    id,
    name: metadata?.name ?? id,
    entry,
    files,
    description: metadata?.description,
    supportedTargets: supportedTargets?.length ? supportedTargets : undefined,
    defaultTargetId,
    targetEntries: packInfo?.targetEntries,
    hidden: metadata?.hidden,
    category: metadata?.category,
    display: metadata?.display,
    wasmRealThreads: metadata?.wasmRealThreads,
    wasmWebApp: metadata?.wasmWebApp,
    featured: metadata?.featured,
    webgpu: metadata?.webgpu
  };
  return descriptor;
}


function stripOrderPrefix(name: string): string {
  return name.replace(/^\d+\.\s+/, "");
}

async function collectExampleFiles(
  root: string,
  relativeBase: string
): Promise<ExampleFileDescriptor[]> {
  const entries = await safeReadDir(root);
  const files: ExampleFileDescriptor[] = [];

  for (const entry of entries) {
    if (entry.name.startsWith(".")) continue;
    const relativePath = path.posix.join(relativeBase, entry.name);
    const fullPath = path.join(root, entry.name);

    if (entry.isDirectory()) {
      const nested = await collectExampleFiles(fullPath, relativePath);
      files.push(...nested);
      continue;
    }

    if (entry.isFile()) {
      const ext = path.extname(entry.name).toLowerCase();
      const kind = classifyExtension(ext);
      if (!kind) continue;
      const descriptor: ExampleFileDescriptor = {
        path: relativePath,
        name: entry.name,
        kind
      };
      if (kind !== "text") {
        try {
          const st = await stat(fullPath);
          descriptor.size = st.size;
        } catch {
          // Best-effort: leave size undefined if stat fails.
        }
      }
      files.push(descriptor);
    }
  }

  // Sort: text files first, then images, then fonts. Within each
  // group, sort by path so directories cluster. Keeps the source
  // files at the top of the list where the user looks for them.
  const groupOrder: Record<ExampleFileKind, number> = {
    text: 0,
    image: 1,
    font: 2,
    binary: 3
  };
  return files.sort((a, b) => {
    const ga = groupOrder[a.kind];
    const gb = groupOrder[b.kind];
    if (ga !== gb) return ga - gb;
    return a.path.localeCompare(b.path);
  });
}

async function safeReadDir(dir: string) {
  try {
    return await readdir(dir, { withFileTypes: true });
  } catch (error) {
    console.warn(`[examples] Failed to read directory ${dir}`, error);
    return [];
  }
}

/** Roots a relative example path may resolve into besides the examples root
 * itself: the stress and checks roots (their records' paths are `../stress/<id>/…`). */
let EXTRA_ROOTS: string[] = [];
export function setExtraExampleRoots(roots: string[]) {
  EXTRA_ROOTS = roots.map((root) => path.resolve(root));
}

export async function readExampleFile(root: string, relativePath: string): Promise<string> {
  const safePath = sanitizePath(root, relativePath);
  return readFile(safePath, "utf8");
}

/** Read an example asset as raw bytes — used for images and fonts
 * that the in-browser viewer renders inline. The path is sanitized
 * to stay inside the examples root so a crafted query can't escape. */
export async function readExampleAsset(
  root: string,
  relativePath: string
): Promise<Buffer> {
  const safePath = sanitizePath(root, relativePath);
  return readFile(safePath);
}

export async function writeExampleFile(root: string, relativePath: string, contents: string) {
  const safePath = sanitizePath(root, relativePath);
  await writeFile(safePath, contents, "utf8");
}

function sanitizePath(root: string, relativePath: string): string {
  const resolvedRoot = path.resolve(root);
  const resolved = path.resolve(resolvedRoot, relativePath);
  const inside = (base: string) => resolved === base || resolved.startsWith(base + path.sep);
  if (!inside(resolvedRoot) && !EXTRA_ROOTS.some(inside)) {
    throw new Error("Invalid example path");
  }
  return resolved;
}

function resolveEntryFile(
  files: ExampleFileDescriptor[],
  metadataEntry: string | undefined,
  relativeBase: string
) {
  if (typeof metadataEntry === "string" && metadataEntry.trim().length > 0) {
    const normalized = path
      .join(relativeBase, metadataEntry)
      .split(path.sep)
      .join(path.posix.sep);
    const match = files.find((file) => file.path === normalized);
    if (match) return match.path;
    console.warn(
      `[examples] Metadata entry "${metadataEntry}" not found for ${relativeBase}, falling back to default entry.`
    );
  }
  return files.find((file) => file.path.endsWith("Main.rae") || file.path.endsWith("main.rae"))?.path ?? files[0].path;
}

async function readExamplePackFiles(
  dir: string,
  exampleId: string,
  compilerBinPath: string
): Promise<RaePackFiles | null> {
  const packPath = await findRaePackFile(dir);
  if (!packPath) return null;
  const [metadata, pack] = await Promise.all([
    readRaePackMetadata(packPath),
    readRaePack(compilerBinPath, packPath)
  ]);
  const packInfo = pack ? makeExamplePackInfo(pack, exampleId) : null;
  return { path: packPath, metadata, packInfo };
}

function makeExamplePackInfo(
  pack: RaePackJson,
  exampleId: string
): ExamplePackInfo | null {
  if (!pack || !Array.isArray(pack.targets)) return null;

  const targetEntries: Record<string, string> = {};
  const supportedTargets: string[] = [];
  pack.targets.forEach((target) => {
    if (!target || typeof target.id !== "string" || typeof target.entry !== "string") {
      return;
    }
    const entry = normalizePackEntry(target.entry);
    const entryPath = path.posix.join(exampleId, entry.replace(/^\/+/, ""));
    targetEntries[target.id] = entryPath;
    supportedTargets.push(target.id);
  });
  const defaultTargetId =
    typeof pack.defaultTarget === "string" && targetEntries[pack.defaultTarget]
      ? pack.defaultTarget
      : undefined;
  const entry =
    (defaultTargetId && targetEntries[defaultTargetId]) ||
    targetEntries[supportedTargets[0] ?? ""] ||
    undefined;

  return {
    entry,
    supportedTargets: supportedTargets.length ? supportedTargets : undefined,
    defaultTargetId,
    targetEntries: Object.keys(targetEntries).length ? targetEntries : undefined
  };
}

async function readRaePackMetadata(packPath: string): Promise<ExampleMetadata | null> {
  try {
    const contents = await readFile(packPath, "utf8");
    return parseRaePackMetadata(contents);
  } catch (error) {
    console.warn(`[examples] Failed to read raepack metadata for ${packPath}`, error);
    return null;
  }
}

function parseRaePackMetadata(contents: string): ExampleMetadata {
  const metadata: ExampleMetadata = {};
  const name = readTopLevelStringField(contents, "name");
  const description = readTopLevelStringField(contents, "description");
  const category = readTopLevelStringField(contents, "category");
  const defaultTarget = readTopLevelBareField(contents, "defaultTarget");
  const wasmRealThreads = readTopLevelBoolishField(contents, "wasmRealThreads");
  const wasmWebApp = readTopLevelBoolishField(contents, "wasmWebApp");
  const featured = readTopLevelBoolishField(contents, "featured");
  const webgpu = readTopLevelBoolishField(contents, "webgpu");
  const displayBlock = readTopLevelBlock(contents, "display");
  const actionsBlock = readTopLevelBlock(contents, "actions");

  if (name) metadata.name = name;
  if (description) metadata.description = description;
  if (category) metadata.category = category;
  if (defaultTarget) metadata.defaultTargetId = defaultTarget;
  if (wasmRealThreads !== undefined) metadata.wasmRealThreads = wasmRealThreads;
  if (wasmWebApp !== undefined) metadata.wasmWebApp = wasmWebApp;
  if (featured !== undefined) metadata.featured = featured;
  if (webgpu !== undefined) metadata.webgpu = webgpu;
  if (displayBlock) {
    const width = readNumericField(displayBlock, "width");
    const height = readNumericField(displayBlock, "height");
    if (width !== undefined && height !== undefined) {
      metadata.display = { width, height };
    }
  }
  if (actionsBlock) {
    metadata.actions = parseRaePackActions(actionsBlock);
  }
  const stressBlock = readTopLevelBlock(contents, "stress");
  if (stressBlock) {
    const stress = parseRaePackStress(stressBlock);
    if (stress) metadata.stress = stress;
  }

  return metadata;
}

/** The `stress` block (docs/stress-tests.md): verdict, expect, elsewhere,
 * fixedBy. A block without a valid verdict/outcome is dropped so a
 * half-written pack cannot show up as a case with no expectation. */
function parseRaePackStress(block: string): StressInfo | undefined {
  const verdict = readTopLevelStringField(block, "verdict");
  if (verdict !== "handles" && verdict !== "footgun") return undefined;
  const expectBlock = readTopLevelBlock(block, "expect");
  if (!expectBlock) return undefined;
  const outcome = readTopLevelStringField(expectBlock, "outcome");
  if (outcome !== "compile-error" && outcome !== "run") return undefined;
  const expect: StressInfo["expect"] = { outcome };
  const diagnostic = readTopLevelStringField(expectBlock, "diagnostic");
  if (diagnostic !== undefined) expect.diagnostic = diagnostic;
  const exitCode = readNumericField(expectBlock, "exitCode");
  if (exitCode !== undefined) expect.exitCode = exitCode;
  const stdout = readTopLevelStringField(expectBlock, "stdout");
  if (stdout !== undefined) expect.stdout = stdout;
  const stdoutMatches = readTopLevelStringField(expectBlock, "stdoutMatches");
  if (stdoutMatches !== undefined) expect.stdoutMatches = stdoutMatches;
  const stderr = readTopLevelStringField(expectBlock, "stderr");
  if (stderr !== undefined) expect.stderr = stderr;
  const stderrMatches = readTopLevelStringField(expectBlock, "stderrMatches");
  if (stderrMatches !== undefined) expect.stderrMatches = stderrMatches;
  const elsewhere: Record<string, string> = {};
  const elsewhereBlock = readTopLevelBlock(block, "elsewhere");
  if (elsewhereBlock) {
    for (const line of elsewhereBlock.split("\n")) {
      const match = /^\s*([A-Za-z][A-Za-z0-9]*):\s*"/.exec(line);
      if (!match) continue;
      const value = readTopLevelStringField(elsewhereBlock, match[1]!);
      if (value !== undefined) elsewhere[match[1]!] = value;
    }
  }
  const fixedBy = readTopLevelStringField(block, "fixedBy");
  return { verdict, expect, elsewhere, fixedBy: fixedBy || undefined };
}

function parseRaePackActions(actionsBlock: string): ExampleActionMetadata[] {
  const actions: ExampleActionMetadata[] = [];
  let index = 0;
  while (index < actionsBlock.length) {
    const action = readBlockFrom(actionsBlock, "action", index);
    if (!action) break;
    const id = readTopLevelStringField(action.body, "id");
    const command = readTopLevelStringField(action.body, "command");
    if (id && command) {
      actions.push({
        id,
        label: readTopLevelStringField(action.body, "label") ?? id,
        description: readTopLevelStringField(action.body, "description"),
        command: unescapeRaePackString(command),
        targetId: readTopLevelBareField(action.body, "target")
      });
    }
    index = action.end;
  }
  return actions;
}

function readTopLevelStringField(contents: string, field: string): string | undefined {
  const value = readTopLevelField(contents, field);
  if (!value || !value.startsWith("\"")) return undefined;
  return unescapeRaePackString(readQuotedString(value));
}

function readTopLevelBareField(contents: string, field: string): string | undefined {
  const value = readTopLevelField(contents, field);
  if (!value || value.startsWith("\"") || value.startsWith("{")) return undefined;
  return value.split(/\s+/)[0]?.trim() || undefined;
}

function readTopLevelBoolishField(contents: string, field: string): boolean | undefined {
  const raw = readTopLevelStringField(contents, field) ?? readTopLevelBareField(contents, field);
  if (raw === "true") return true;
  if (raw === "false") return false;
  return undefined;
}

function readTopLevelBlock(contents: string, field: string): string | undefined {
  const block = readBlockFrom(contents, field, 0);
  return block?.body;
}

function readNumericField(contents: string, field: string): number | undefined {
  const value = readTopLevelField(contents, field);
  if (!value) return undefined;
  const parsed = Number.parseFloat(value);
  return Number.isFinite(parsed) ? parsed : undefined;
}

function readTopLevelField(contents: string, field: string): string | undefined {
  let depth = 0;
  let inString = false;
  let escaped = false;
  for (let i = 0; i < contents.length; i++) {
    const ch = contents[i];
    if (inString) {
      if (escaped) {
        escaped = false;
      } else if (ch === "\\") {
        escaped = true;
      } else if (ch === "\"") {
        inString = false;
      }
      continue;
    }
    if (ch === "\"") {
      inString = true;
      continue;
    }
    if (ch === "{") {
      depth++;
      continue;
    }
    if (ch === "}") {
      depth = Math.max(0, depth - 1);
      continue;
    }
    if ((depth !== 0 && depth !== 1) || !matchesFieldAt(contents, i, field)) continue;
    const colon = skipWhitespace(contents, i + field.length);
    if (contents[colon] !== ":") continue;
    const start = skipWhitespace(contents, colon + 1);
    return readFieldValue(contents, start);
  }
  return undefined;
}

function readBlockFrom(
  contents: string,
  field: string,
  fromIndex: number
): { body: string; end: number } | null {
  let depth = 0;
  let inString = false;
  let escaped = false;
  for (let i = fromIndex; i < contents.length; i++) {
    const ch = contents[i];
    if (inString) {
      if (escaped) {
        escaped = false;
      } else if (ch === "\\") {
        escaped = true;
      } else if (ch === "\"") {
        inString = false;
      }
      continue;
    }
    if (ch === "\"") {
      inString = true;
      continue;
    }
    if (ch === "{") {
      depth++;
      continue;
    }
    if (ch === "}") {
      depth = Math.max(0, depth - 1);
      continue;
    }
    if ((depth !== 0 && depth !== 1) || !matchesFieldAt(contents, i, field)) continue;
    const colon = skipWhitespace(contents, i + field.length);
    if (contents[colon] !== ":") continue;
    const open = skipWhitespace(contents, colon + 1);
    if (contents[open] !== "{") continue;
    const close = findMatchingBrace(contents, open);
    if (close === -1) return null;
    return { body: contents.slice(open + 1, close), end: close + 1 };
  }
  return null;
}

function readFieldValue(contents: string, start: number): string {
  if (contents[start] === "\"") return readQuotedString(contents.slice(start));
  if (contents[start] === "{") {
    const close = findMatchingBrace(contents, start);
    return close === -1 ? contents.slice(start).trim() : contents.slice(start, close + 1).trim();
  }
  let end = start;
  while (end < contents.length && contents[end] !== "\n" && contents[end] !== "\r") {
    end++;
  }
  return contents.slice(start, end).trim();
}

function readQuotedString(contents: string): string {
  let escaped = false;
  for (let i = 1; i < contents.length; i++) {
    const ch = contents[i];
    if (escaped) {
      escaped = false;
      continue;
    }
    if (ch === "\\") {
      escaped = true;
      continue;
    }
    if (ch === "\"") {
      return contents.slice(0, i + 1);
    }
  }
  return contents;
}

function unescapeRaePackString(value: string): string {
  const inner = value.startsWith("\"") && value.endsWith("\"")
    ? value.slice(1, -1)
    : value;
  return inner
    .replace(/\\([{}])/g, "$1")
    .replace(/\\"/g, "\"")
    .replace(/\\\\/g, "\\")
    .replace(/\\n/g, "\n")
    .replace(/\\t/g, "\t");
}

function findMatchingBrace(contents: string, openIndex: number): number {
  let depth = 0;
  let inString = false;
  let escaped = false;
  for (let i = openIndex; i < contents.length; i++) {
    const ch = contents[i];
    if (inString) {
      if (escaped) {
        escaped = false;
      } else if (ch === "\\") {
        escaped = true;
      } else if (ch === "\"") {
        inString = false;
      }
      continue;
    }
    if (ch === "\"") {
      inString = true;
      continue;
    }
    if (ch === "{") {
      depth++;
    } else if (ch === "}") {
      depth--;
      if (depth === 0) return i;
    }
  }
  return -1;
}

function matchesFieldAt(contents: string, index: number, field: string): boolean {
  if (!contents.startsWith(field, index)) return false;
  const before = contents[index - 1] ?? " ";
  const after = contents[index + field.length] ?? " ";
  return !/[A-Za-z0-9_]/.test(before) && !/[A-Za-z0-9_]/.test(after);
}

function skipWhitespace(contents: string, index: number): number {
  let i = index;
  while (i < contents.length && /\s/.test(contents[i])) i++;
  return i;
}

async function findRaePackFile(dir: string): Promise<string | null> {
  const entries = await safeReadDir(dir);
  const packs = entries
    .filter((entry) => entry.isFile() && entry.name.endsWith(".raepack"))
    .map((entry) => entry.name)
    .sort();
  if (!packs.length) {
    return null;
  }
  if (packs.length > 1) {
    console.warn(`[examples] Multiple .raepack files found in ${dir}. Using ${packs[0]}.`);
  }
  return path.join(dir, packs[0]);
}

async function readRaePack(
  compilerBinPath: string,
  packPath: string
): Promise<RaePackJson | null> {
  try {
    await stat(compilerBinPath);
  } catch {
    console.warn(`[examples] Compiler binary missing at ${compilerBinPath}.`);
    return null;
  }

  return await new Promise((resolve) => {
    const child = spawn(compilerBinPath, ["pack", "--json", packPath], {
      cwd: path.dirname(compilerBinPath),
      env: process.env
    });
    let stdout = "";
    let stderr = "";
    child.stdout?.setEncoding("utf8");
    child.stderr?.setEncoding("utf8");
    child.stdout?.on("data", (chunk: string) => {
      stdout += chunk;
    });
    child.stderr?.on("data", (chunk: string) => {
      stderr += chunk;
    });
    child.on("error", (error) => {
      console.warn(`[examples] Failed to run rae pack: ${error}`);
      resolve(null);
    });
    child.on("close", (code) => {
      if (code !== 0) {
        const message = stderr.trim() || `rae pack exited with ${code}`;
        console.warn(`[examples] Failed to parse ${packPath}: ${message}`);
        resolve(null);
        return;
      }
      try {
        const parsed = JSON.parse(stdout) as RaePackJson;
        resolve(parsed);
      } catch (error) {
        console.warn(`[examples] Invalid raepack JSON for ${packPath}`, error);
        resolve(null);
      }
    });
  });
}

function normalizePackEntry(entry: string): string {
  const normalized = entry.replace(/\\/g, "/");
  const cleaned = normalized.replace(/^\.\//, "");
  return path.posix.normalize(cleaned);
}

function normalizeExampleActions(
  exampleId: string,
  actions: ExampleActionMetadata[] | undefined
): ExampleActionMetadata[] {
  if (!Array.isArray(actions)) return [];
  const normalized: ExampleActionMetadata[] = [];
  actions.forEach((action, index) => {
    if (!action || typeof action !== "object") {
      console.warn(`[examples] Invalid action entry in ${exampleId} metadata at index ${index}.`);
      return;
    }
    if (!action.id || typeof action.id !== "string") {
      console.warn(
        `[examples] Action entry at index ${index} in ${exampleId} metadata is missing an id.`
      );
      return;
    }
    if (!action.command || typeof action.command !== "string") {
      console.warn(
        `[examples] Action "${action.id}" in ${exampleId} metadata missing command. Skipping.`
      );
      return;
    }
    normalized.push({
      id: action.id,
      label: action.label ?? action.id,
      description: action.description,
      command: action.command,
      targetId: action.targetId
    });
  });
  return normalized;
}

export function resolveExampleAction(exampleId: string, actionId: string) {
  const actions = ACTION_REGISTRY.get(exampleId);
  if (!actions) return null;
  return actions.find((action) => action.id === actionId) ?? null;
}

export async function listSimulatedDownloads(
  examplesRoot: string,
  exampleId: string
): Promise<ExampleDownloads> {
  if (!exampleId) return [];
  const baseDir = path.resolve(examplesRoot, exampleId, ".simulated_downloads");
  let profiles = [];
  try {
    profiles = await readdir(baseDir, { withFileTypes: true });
  } catch (error) {
    const nodeError = error as NodeJS.ErrnoException;
    if (nodeError.code === "ENOENT") {
      return [];
    }
    console.warn(`[examples] Failed to read simulated downloads for ${exampleId}`, error);
    return [];
  }
  const downloads: ExampleDownloads = [];
  for (const profile of profiles) {
    if (!profile.isDirectory()) continue;
    const profileDir = path.join(baseDir, profile.name);
    const entries = await safeReadDir(profileDir);
    const versionedBuilds = new Map<string, Array<{ name: string; path: string; files: Array<{ name: string; size: number; hash: string }> }>>();
    const legacyBuilds: Array<{ name: string; path: string; files: Array<{ name: string; size: number; hash: string }> }> = [];

    for (const entry of entries) {
      if (!entry.isDirectory()) continue;
      const entryPath = path.join(profileDir, entry.name);
      const children = await safeReadDir(entryPath);
      const hasFiles = children.some((child) => child.isFile());
      const hasDirs = children.some((child) => child.isDirectory());

      if (hasFiles) {
        const files = await collectDownloadFiles(entryPath);
        legacyBuilds.push({
          name: entry.name,
          path: path.relative(baseDir, entryPath).split(path.sep).join(path.posix.sep),
          files
        });
        continue;
      }

      if (hasDirs) {
        const builds = [];
        for (const child of children) {
          if (!child.isDirectory()) continue;
          const buildPath = path.join(entryPath, child.name);
          const files = await collectDownloadFiles(buildPath);
          builds.push({
            name: child.name,
            path: path.relative(baseDir, buildPath).split(path.sep).join(path.posix.sep),
            files
          });
        }
        builds.sort((a, b) => b.name.localeCompare(a.name));
        versionedBuilds.set(entry.name, builds);
      }
    }

    if (legacyBuilds.length) {
      legacyBuilds.sort((a, b) => b.name.localeCompare(a.name));
      downloads.push({ profile: profile.name, version: "default", builds: legacyBuilds });
    }

    for (const [version, builds] of versionedBuilds) {
      downloads.push({ profile: profile.name, version, builds });
    }
  }

  return downloads.sort((a, b) => {
    if (a.profile !== b.profile) {
      return a.profile.localeCompare(b.profile);
    }
    return a.version.localeCompare(b.version);
  });
}

async function collectDownloadFiles(dir: string) {
  const entries = await safeReadDir(dir);
  const result: Array<{ name: string; size: number; hash: string }> = [];
  for (const entry of entries) {
    if (!entry.isFile()) continue;
    const filePath = path.join(dir, entry.name);
    try {
      const buffer = await readFile(filePath);
      const hash = createHash("sha256").update(buffer).digest("hex");
      result.push({
        name: entry.name,
        size: buffer.length,
        hash
      });
    } catch (error) {
      console.warn(`[examples] Failed to read download artifact ${filePath}`, error);
    }
  }
  return result.sort((a, b) => a.name.localeCompare(b.name));
}
