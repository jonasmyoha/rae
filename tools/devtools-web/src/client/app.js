import { loadRaeSyntax } from "./raeSyntax.js";

const statusFeed = document.getElementById("status-feed");
const connectionStatus = document.getElementById("connection-status");
const runTestsBtn = document.getElementById("run-tests-btn");
const stopTestsBtn = document.getElementById("stop-tests-btn");
const disabledTestsInput = document.getElementById("disabled-tests-input");
const includeExamplesToggle = document.getElementById("include-examples-toggle");
const parallelTestsToggle = document.getElementById("parallel-tests-toggle");
const testStatusChip = document.getElementById("test-status-chip");
const testTimer = document.getElementById("test-timer");
const testLog = document.getElementById("test-log");
const buildStatusChip = document.getElementById("build-status-chip");
const buildLog = document.getElementById("build-log");
const copyTestLogBtn = document.getElementById("copy-test-log-btn");
const copyNextStepsBtn = document.getElementById("copy-next-steps-btn");
const copyBuildLogBtn = document.getElementById("copy-build-log-btn");
const nextStepsList = document.querySelector("#next-steps-panel ol");
const testList = document.getElementById("test-list");
const testSummaryText = document.getElementById("test-summary-text");
const summaryPassCount = document.getElementById("summary-pass-count");
const summaryFailCount = document.getElementById("summary-fail-count");
const testDetail = document.getElementById("test-detail");
const testHistoryDetail = document.getElementById("test-history-detail");
const viewToggleButtons = document.querySelectorAll("[data-view-target]");
const appViews = document.querySelectorAll("[data-view]");
const statsViewContainer = document.querySelector('[data-view="statistics"]');
const statsViewRefreshBtn = document.getElementById("stats-view-refresh");
const buildTestBtn = document.getElementById("build-test-btn");
const statsTestsList = document.getElementById("stats-tests-list");
const statsTestsMoreBtn = document.getElementById("stats-tests-more");
const statsBuildsList = document.getElementById("stats-builds-list");
const statsBuildsMoreBtn = document.getElementById("stats-builds-more");
const runTestLiveBtn = document.getElementById("run-test-live-btn");
const runTestCompiledBtn = document.getElementById("run-test-compiled-btn");
const lineCountCanvas = document.getElementById("line-count-chart");
const compilerSpeedCanvas = document.getElementById("compiler-speed-chart");
const compilerSpeedEmpty = document.getElementById("compiler-speed-empty");
const statsSpeedList = document.getElementById("stats-speed-list");
const statsSpeedMoreBtn = document.getElementById("stats-speed-more");
const lineCountSummary = document.getElementById("line-count-summary");
const lineCountEmpty = document.getElementById("line-count-empty");
const lineCountHistory = document.getElementById("line-count-history");
const lineCountMoreBtn = document.getElementById("line-count-more");
const testDurationCanvas = document.getElementById("test-duration-chart");
const testDurationEmpty = document.getElementById("test-duration-empty");
const buildDurationCanvas = document.getElementById("build-duration-chart");
const buildDurationEmpty = document.getElementById("build-duration-empty");
const errorIndicator = document.getElementById("error-indicator");
const errorCount = document.getElementById("error-count");
const errorModal = document.getElementById("error-log-modal");
const errorLogList = document.getElementById("error-log-list");
const errorLogEmpty = document.getElementById("error-log-empty");
const errorLogClose = document.getElementById("error-log-close");
const errorLogBackdrop = document.getElementById("error-log-backdrop");
const testFileTree = document.getElementById("test-file-tree");
const testSourceTitle = document.getElementById("test-source-title");
const testSourceCode = document.getElementById("test-source-code");
const copyTestSourceBtn = document.getElementById("copy-test-source-btn");
const testFilesList = document.getElementById("test-files-list");
const buildBtn = document.getElementById("build-btn");
const cleanBtn = document.getElementById("clean-btn");
const rebuildBtn = document.getElementById("rebuild-btn");
const copyBuildErrorsBtn = document.getElementById("copy-build-errors-btn");
const inspectorTabs = document.querySelectorAll("[data-inspector-tab]");
const exampleListEl = document.getElementById("example-list");
const exampleStatusChip = document.getElementById("example-status-chip");
const stopExampleBtn = document.getElementById("stop-example-btn");
const restartExampleBtn = document.getElementById("restart-example-btn");
const toggleEditExampleBtn = document.getElementById("toggle-edit-example-btn");
const saveExampleBtn = document.getElementById("save-example-btn");
const exampleOutput = document.getElementById("example-output");
const copyExampleOutputBtn = document.getElementById("copy-example-output-btn");
const copyExampleErrorsBtn = document.getElementById("copy-example-errors-btn");
const copyExamplePathBtn = document.getElementById("copy-example-path-btn");
const testErrorsSummary = document.getElementById("test-errors-summary");
const testErrorsLog = document.getElementById("test-errors-log");
const copyTestErrorsBtn = document.getElementById("copy-test-errors-btn");
const exampleTitle = document.getElementById("example-title");
const exampleEntryLabel = document.getElementById("example-entry");
const exampleScreenshotsEl = document.getElementById("example-screenshots");
const exampleFilesList = document.getElementById("example-files");
const exampleSourceTitle = document.getElementById("example-source-title");
const exampleSourceCode = document.getElementById("example-source-code");
const exampleEditor = document.getElementById("example-editor");
const exampleArtifactsList = document.getElementById("example-artifacts-list");
const exampleArtifactsTitle = document.getElementById("example-artifacts-title");
const exampleArtifactsHint = document.getElementById("example-artifacts-hint");
const exampleTargetActions = document.getElementById("example-target-actions");
const exampleCustomActions = document.getElementById("example-custom-actions");
const exampleDownloadsSection = document.getElementById("example-downloads");
const exampleDownloadsList = document.getElementById("example-downloads-list");
const exampleDownloadsHint = document.getElementById("example-downloads-hint");

// New View Elements
const whyReadmeEl = document.getElementById("why-readme");
const showcaseFileList = document.getElementById("showcase-file-list");
const showcaseSourceTitle = document.getElementById("showcase-source-title");
const showcaseSourceCode = document.getElementById("showcase-source-code");
const showcaseWatchBtn = document.getElementById("showcase-watch-btn");

// (WHY_EXAMPLES removed — the Why page now renders README.md, #640)

let socket;
let reconnectTimer;
let heartbeatTimer;
let latestRunId = null;
let latestBuildRunId = null;
let currentBuildVersion = null;
let defaultTargetId = null;
let testCases = new Map();
let testHistory = {};
let summaryCounts = { passed: 0, failed: 0 };
// How many cases the last whole-suite run reported (server-supplied), shown as
// "212 of ~1719 cases" while a run counts up; null when none is recorded yet.
// Cleared by the final summary, whose totals are counted another way.
let expectedCaseCount = null;
let selectedTestName = null;
let testFilesTree = [];
let selectedTestFile = null;
let selectedTestSource = "";
let allTestLogLines = [];
let examplesBgFrame = null;
let allBuildLogLines = [];
let allExampleLogLines = [];

// Classifies a stderr line as "warning" (yellow) or "stderr" (red, default).
// Compiler diagnostics span multiple lines (header + source pointer + caret),
// so we keep state and let continuation lines inherit the last severity until
// a non-diagnostic line resets it.
function makeStreamClassifier() {
  let lastLevel = null;
  return {
    classify(text, stream) {
      if (stream !== "stderr") { lastLevel = null; return stream; }
      // Machine lines on stderr — the compiler's @@RAE_…@@ sentinels and the
      // renderer's per-frame [wgpu-report] — are neither errors nor warnings:
      // orange, so the eye skips them and red keeps meaning "something broke".
      if (/^@@RAE_[A-Z_]+@@/.test(text) || /^\[wgpu-report\b/.test(text)) { lastLevel = null; return "machine"; }
      if (/\berror:/.test(text)) { lastLevel = "error"; return "stderr"; }
      if (/\bwarning:/.test(text)) { lastLevel = "warning"; return "warning"; }
      const isContinuation = /^\s*(\d+\s*)?\|/.test(text)
        || /^\s*\^/.test(text)
        || /^\s*~+/.test(text)
        || /^\d+\s+warnings?\s+generated/i.test(text)
        || /^\d+\s+errors?\s+generated/i.test(text);
      if (isContinuation) {
        return lastLevel === "warning" ? "warning" : "stderr";
      }
      lastLevel = null;
      return "stderr";
    },
    reset() { lastLevel = null; }
  };
}

const testLineClassifier = makeStreamClassifier();
const buildLineClassifier = makeStreamClassifier();
const exampleLineClassifier = makeStreamClassifier();

// Returns true if a captured line should count as a *real* error for
// pass/fail accounting. gcc/clang warnings, raylib's INFO/WARNING console
// chatter, and our own status markers don't count.
// Which stderr lines count as a FAILURE in a Run-all report. Everything a
// program writes to stderr is not an error: the compiler's machine-readable
// sentinels (@@RAE_…@@), the renderer's per-frame resource reports, the
// runtime's warnings and the crash handler's [rae crash] backtrace preamble
// all go there. Only a line that reads as an error (a Rae diagnostic
// `file:line:col: message`, a `runtime error:`, a `rae:` crash line, a C
// compiler error, `error:` anywhere) is one. Unknown stderr text is NOT
// treated as an error — until the batch actually saw its output lines (a
// bug fixed with the Stress tab), this function ran on nothing and every
// example passed; the moment it saw them, ten featured examples went red on
// their sentinels alone.
function isRealError(text, stream) {
  if (stream !== "stderr") return false;
  if (!text || !text.trim()) return false;
  if (text.startsWith("●")) return false;
  if (/^@@RAE_[A-Z_]+@@/.test(text)) return false;
  if (/^\[wgpu-report\b/.test(text)) return false;
  if (/^(warning|note):/.test(text)) return false;
  if (/^\S+:\d+: warning:/.test(text)) return false;
  if (/\bwarning:/.test(text)) return false;
  if (/^\d+\s+warnings?\s+generated/i.test(text)) return false;
  if (/^INFO:/.test(text) || /^WARNING:/.test(text)) return false;
  if (/^\s*(\d+\s*)?\|/.test(text)) return false;
  if (/^\s*\^/.test(text)) return false;
  if (/^\s*~+/.test(text)) return false;
  // What an error LOOKS like; anything else on stderr is chatter.
  if (/^\S+:\d+(:\d+)?: /.test(text)) return true;      // Rae / C diagnostic with a position
  if (/\b(runtime )?error\b/i.test(text)) return true;   // `error:`, `runtime error:`, `fatal error:`
  if (/^rae: /.test(text)) return true;                  // the crash handler's one-liners
  if (/^\[rae crash\]/.test(text)) return true;
  if (/\b(panic|abort|segmentation fault|trace trap|killed)\b/i.test(text)) return true;
  return false;
}
let raeSyntax = null;
let testDirectoryMap = new Map();
const errorEntries = [];
const TEST_TREE_REFRESH_MS = 60000;
const MAX_EXAMPLE_OUTPUT_LINES = 500;

/*
 * A log pane keeps the WHOLE run and you scroll it. Dropping old lines was
 * wrong: a log you cannot scroll back through is not a log. What made the
 * Compiler tab stop being one screen was never the line count — it was the
 * pane's height, which had `max-height: none` on a chain whose only limit was
 * `body { min-height: 100vh }` (a floor, not a ceiling), so every appended
 * line made the PAGE taller instead of scrolling inside the pane. That is
 * fixed in the stylesheet; the lines stay.
 */

const HEARTBEAT_STALE_MS = 60000;
let testTreeRefreshTimer = null;
let knownTests = new Map();
let examples = [];
let exampleCategories = [];
// Top-level example collections: the "Examples", "2D renderer" and "Raytracer"
// nav tabs all share the SAME examples DOM + render path (DRY), differing only
// by which example categories they show. Raytracer/2D Renderer examples are
// tagged via their .raepack "category"; the Examples tab shows the rest.
const EXAMPLE_COLLECTIONS = {
  // FIRST, and membership works differently from every other tab: the rest own
  // a set of .raepack `category` labels, this one collects a `featured` FLAG.
  // That is what lets an example be here AND in 3D Renderer at the same time,
  // rather than having to give up its own category to be featured.
  featured: {
    title: "Featured",
    subtitle: "The examples worth opening first — the most complete and the best looking, gathered from every category."
  },
  examples: {
    title: "Examples",
    subtitle: "High-performance logic, interactive simulations, and system design patterns."
  },
  ui: {
    title: "UI",
    subtitle: "Application UI built on the Rae 2D renderer — scenes, layout, theming, scrolling and hot reload, at real app scale — plus the UI editor (121), a viewer that opens any .raescene file."
  },
  renderer2d: {
    title: "2D renderer",
    subtitle: "Stepping examples for the Rae WebGPU 2D / UI renderer (docs/webgpu-2d-ui-renderer.md)."
  },
  renderer3d: {
    title: "3D renderer",
    subtitle: "The Rae WebGPU 3D renderer (docs/webgpu-3d-renderer.md), from the first raymarch and PBR seeds to the deferred renderer, its forward twins (metaballs and the walker, each deferred then forward), procedural generation and water."
  },
  raytracer: {
    title: "Raytracer",
    subtitle: "Path tracers from One Weekend to interactive WebGPU — Live, Compiled and WASM."
  },
  // The foot-gun cases (docs/stress-tests.md). Membership is the record's
  // origin (scanned from stress/), not a category; the subtitle is the
  // scoreboard, rendered by renderStressScoreboard.
  // The hardware checks (checks/README.md): programs that test the GPU layer
  // on a real GPU or in a browser and exit 0 when they pass. Membership is the
  // record's origin (scanned from checks/), like the stress cases.
  checks: {
    title: "Checks",
    subtitle: "Hardware checks, not examples: each one tests a part of the GPU layer on a real GPU (or the browser runtime) and exits 0 when it passes. Run all of them with checks/run.sh."
  },
  // The perf tools (docs/profiling.md): Rae Perf, the capture viewer (example 151), and the
  // programs streaming to it live (its status file, /api/perf/live).
  perf: {
    title: "Perf",
    subtitle: "Rae Perf opens .raeperf captures and shows the programs that stream to it: start one with RAE_PROFILE=1 RAE_PERF_LIVE=<this machine>:7470, or open the perf HUD in an app (the debug button, Performance) and save its last 10 s."
  },
  stress: {
    title: "Stress",
    subtitle: "Small programs that poke one classic language foot gun each — and say in the open whether Rae handles it or still gets it wrong."
  }
};
// Category labels (.raepack "category") owned by a non-default collection.
const COLLECTION_CATEGORIES = {
  ui: ["UI"],
  renderer2d: ["2D Renderer"],
  renderer3d: ["3D Renderer"],
  raytracer: ["Raytracer"],
  perf: ["Tools"]
};
let currentExampleCollection = "examples";
let selectedExampleId = null;
let selectedExampleFile = null;
// LIVE-RUN ROSTER. runId -> { runId, exampleId, entry, mode, targetId,
// targetLabel, actionId, actionLabel, startedAt, lines }. Mirrors the
// server's map so the dock can show every running app, and so switching
// examples or tabs no longer has to kill what is already running. The three
// variables below stay as the *selected* example's view of that roster, which
// is what the example page's buttons and status chip read.
const activeExampleRuns = new Map();
// Example whose start request is in flight. Without this, a roster update
// triggered by some other app starting would clear the optimistic
// "Starting…" state before this app's own started event arrives.
let pendingExampleRunId = null;
const RUN_LOG_LIMIT = 600;
let activeExampleRunId = null;
let exampleRunActive = false;
let exampleWatchActive = false;
let activeWasmWebAppModule = null;
let activeExampleActionId = null;
let exampleEditMode = false;
let exampleEditorDirty = false;
let statsViewLoaded = false;
let compilerLineMetrics = [];
let compilerSpeedMetrics = [];
let testDurationMetrics = [];
let buildDurationMetrics = [];
let lineChartFrame = null;
let availableTargets = [];
let lastTestTargetLabel = "";
let lastBuildTargetLabel = "";
let isBatchRunning = false;
let batchResults = [];
// Per-run build/app-start markers from the compiler's @@RAE_BUILD_TIME@@ /
// @@RAE_APP_START@@ lines (parsed by the server into typed events). Keyed by
// runId; the Run-all batch reads them to budget the build and the run
// separately, the example page shows the last build cost.
const exampleBuildTimings = new Map();
const exampleAppStartedAt = new Map();
// runId -> exit code, from example-run-completed; the stress verdict needs it.
const exampleRunExitCodes = new Map();
// runId -> every output line of that run, uncapped, kept until the next
// Run-all. The verdict (single run and batch) reads THIS, not the panel's
// allExampleLogLines: that array is replaced when a run starts, so a "slice
// from where we were" taken before the start event saw nothing.
const exampleRunLines = new Map();
// Latest build cost per example, from /api/stats/example-builds + live events.
let exampleBuildStats = {};
let lastExampleTargetLabel = "";
let currentExampleArtifacts = [];
let currentExampleArtifactsTarget = "";
let currentExampleDownloads = [];
const downloadSelections = new Map();
const numberFormatter = new Intl.NumberFormat(undefined, { maximumFractionDigits: 0 });

function connect() {
  const protocol = window.location.protocol === "https:" ? "wss" : "ws";
  socket = new WebSocket(`${protocol}://${window.location.host}/ws`);

  socket.addEventListener("open", () => {
    setConnectionState("connected");
    socket.send(
      JSON.stringify({
        type: "client-hello",
        version: "dev-preview"
      })
    );
  });

  socket.addEventListener("message", (event) => {
    try {
      const payload = JSON.parse(event.data);
      handleServerEvent(payload);
    } catch (error) {
      console.error("[client] Failed to parse server message", error);
      recordError("WebSocket", `Malformed message: ${getErrorMessage(error)}`);
    }
  });

  socket.addEventListener("close", () => {
    setConnectionState("disconnected");
    scheduleReconnect();
  });

  socket.addEventListener("error", (error) => {
    console.error("[client] WebSocket error", error);
    recordError("WebSocket", getErrorMessage(error));
    socket.close();
  });
}

function scheduleReconnect() {
  if (reconnectTimer) clearTimeout(reconnectTimer);
  reconnectTimer = setTimeout(connect, 1500);
}

// Single dot that covers both transport (WebSocket) and liveness (server
// heartbeat). The two used to be separate pills, but conveyed nearly the
// same thing in practice — the rare "WS open but server hung" case is now
// shown as a yellow "stale" color on the same dot. Full text lives in
// the title attribute (native tooltip on hover).
let lastConnectionState = "connecting";
function setConnectionState(state, timestamp) {
  lastConnectionState = state;
  connectionStatus.classList.remove("is-connected", "is-disconnected", "is-stale");
  let tooltip;
  if (state === "connected") {
    const time = timestamp ? new Date(timestamp).toLocaleTimeString() : null;
    tooltip = time ? `Connected · last heartbeat ${time}` : "Connected";
    connectionStatus.classList.add("is-connected");
  } else if (state === "stale") {
    tooltip = "Server stalled — no heartbeat in 60s";
    connectionStatus.classList.add("is-stale");
  } else if (state === "disconnected") {
    tooltip = "Disconnected — retrying…";
    connectionStatus.classList.add("is-disconnected");
  } else {
    tooltip = "Connecting…";
  }
  connectionStatus.setAttribute("title", tooltip);
  connectionStatus.setAttribute("aria-label", tooltip);
}

function updateHeartbeatIndicator(timestamp) {
  setConnectionState("connected", timestamp);
  if (heartbeatTimer) clearTimeout(heartbeatTimer);
  heartbeatTimer = setTimeout(() => {
    if (lastConnectionState === "connected") setConnectionState("stale");
  }, HEARTBEAT_STALE_MS);
}

function setHeartbeatWaiting() {
  if (heartbeatTimer) {
    clearTimeout(heartbeatTimer);
    heartbeatTimer = undefined;
  }
}

function handleServerEvent(payload) {
  switch (payload.type) {
    case "server-status":
      pushStatusItem(payload.message, payload.timestamp);
      break;
    case "server-info":
      handleServerInfo(payload);
      break;
    case "server-heartbeat":
      updateHeartbeatIndicator(payload.timestamp);
      break;
    case "test-run-started":
      handleTestRunStarted(payload);
      break;
    case "test-run-output":
      handleTestRunOutput(payload);
      break;
    case "test-run-completed":
      handleTestRunCompleted(payload);
      break;
    case "test-run-error":
      handleTestRunError(payload);
      break;
    case "test-case":
      handleTestCase(payload);
      break;
    case "test-summary":
      handleTestSummary(payload);
      break;
    case "build-run-started":
      handleBuildRunStarted(payload);
      break;
    case "build-run-output":
      handleBuildRunOutput(payload);
      break;
    case "build-run-completed":
      handleBuildRunCompleted(payload);
      break;
    case "build-run-error":
      handleBuildRunError(payload);
      break;
    case "example-run-started":
      handleExampleRunStarted(payload);
      break;
    case "example-run-output":
      handleExampleRunOutput(payload);
      break;
    case "example-run-completed":
      handleExampleRunCompleted(payload);
      break;
    case "example-build-timing":
      handleExampleBuildTiming(payload);
      break;
    case "example-build-progress":
      handleExampleBuildProgress(payload);
      break;
    case "example-app-started":
      handleExampleAppStarted(payload);
      break;
    case "example-run-error":
      handleExampleRunError(payload);
      break;
    case "example-run-artifacts":
      handleExampleArtifacts(payload);
      break;
    case "example-runs":
      handleExampleRuns(payload);
      break;
    default:
      console.warn("Unknown payload", payload);
  }
}

function pushStatusItem(message, timestamp = new Date().toISOString()) {
  const container = document.createElement("article");
  container.className = "status-event";

  const timeEl = document.createElement("time");
  timeEl.dateTime = timestamp;
  timeEl.textContent = new Date(timestamp).toLocaleTimeString();

  const messageEl = document.createElement("p");
  messageEl.textContent = message;

  container.appendChild(timeEl);
  container.appendChild(messageEl);
  statusFeed.prepend(container);

  const items = statusFeed.querySelectorAll(".status-event");
  if (items.length > 20) {
    statusFeed.removeChild(items[items.length - 1]);
  }
}

let isBuildingAndTesting = false;
// Declared before the startup code below: setActiveView() runs during module
// evaluation and calls stopPerfLive(), so a `let` further down the file would
// still be uninitialized then and abort the whole script (no tab would work).
let perfLiveTimer = null;
// The stress case whose README panel is shown (renderStressPanel).
let stressPanelFor = null;

pushStatusItem("Waiting for server heartbeat…");
setHeartbeatWaiting();
connect();
updateSummaryText();
const defaultView =
  document.querySelector("[data-view-target].is-active")?.dataset.viewTarget ?? "compiler";
setActiveView(defaultView);

buildTestBtn?.addEventListener("click", () => {
  isBuildingAndTesting = true;
  requestBuildCommand("rebuild", defaultTargetId);
});

runTestsBtn?.addEventListener("click", () => requestTestRun("all"));
runTestLiveBtn?.addEventListener("click", () => requestSingleTestRun("live"));
runTestCompiledBtn?.addEventListener("click", () => requestSingleTestRun("compiled"));

document.addEventListener("keydown", (event) => {
  if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "t") {
    event.preventDefault();
    requestTestRun("all");
  }
});

stopTestsBtn?.addEventListener("click", () => requestStopTests());

if (disabledTestsInput) {
  const saved = localStorage.getItem("rae_disabled_tests");
  if (saved) disabledTestsInput.value = saved;
  disabledTestsInput.addEventListener("input", () => {
    localStorage.setItem("rae_disabled_tests", disabledTestsInput.value);
  });
}

// Graphical example smoke tests default OFF (the button runs fast unit cases
// only). Persist the toggle so a deliberate opt-in survives reloads.
if (includeExamplesToggle) {
  includeExamplesToggle.checked = localStorage.getItem("rae_include_examples") === "1";
  includeExamplesToggle.addEventListener("change", () => {
    localStorage.setItem("rae_include_examples", includeExamplesToggle.checked ? "1" : "0");
  });
}

// Parallel unit cases default ON (#824: ~2.7x, identical verdicts). Persist an
// explicit opt-OUT only — an absent key means on, so a fresh browser gets the
// fast path without ever touching the toggle.
if (parallelTestsToggle) {
  parallelTestsToggle.checked = localStorage.getItem("rae_parallel_tests") !== "0";
  parallelTestsToggle.addEventListener("change", () => {
    localStorage.setItem("rae_parallel_tests", parallelTestsToggle.checked ? "1" : "0");
  });
}

buildBtn?.addEventListener("click", () => requestBuildCommand("build"));
cleanBtn?.addEventListener("click", () => requestBuildCommand("clean"));
rebuildBtn?.addEventListener("click", () => requestBuildCommand("rebuild"));

document.addEventListener("keydown", (event) => {
  if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "b") {
    event.preventDefault();
    requestBuildCommand("build");
  }
});

stopExampleBtn?.addEventListener("click", () => stopExampleRun());
restartExampleBtn?.addEventListener("click", () => triggerExampleRun("restart"));
toggleEditExampleBtn?.addEventListener("click", () => toggleExampleEdit());
saveExampleBtn?.addEventListener("click", () => saveExampleSource());
exampleEditor?.addEventListener("input", () => {
  exampleEditorDirty = true;
  if (saveExampleBtn) {
    saveExampleBtn.disabled = false;
  }
});

viewToggleButtons.forEach((button) => {
  button.addEventListener("click", () => {
    const target = button.dataset.viewTarget ?? "compiler";
    setActiveView(target);
  });
});

statsViewRefreshBtn?.addEventListener("click", () => {
  statsViewLoaded = true;
  refreshStatisticsPanels();
});

window.addEventListener("resize", () => scheduleLineChartRender());

loadRaeSyntax("/rae_syntax.json")
  .then((syntax) => {
    raeSyntax = syntax;
  })
  .catch((error) => {
    recordError("Syntax summary", getErrorMessage(error));
  })
  .finally(() => {
    loadTestFileTree();
    loadExamples();
    loadExampleBuildStats();
  });

// A new example on disk showed up in /api/examples but not in an already-open
// page, because the list was fetched once at load. Re-fetch when the page
// comes back into view or the window regains focus (throttled): loadExamples
// re-renders idempotently and only picks a default selection when there is
// none, so a refresh never yanks the user's selection.
let lastExamplesRefresh = Date.now();
function refreshExamplesIfStale() {
  if (Date.now() - lastExamplesRefresh < 10000) return;
  lastExamplesRefresh = Date.now();
  loadExamples();
}
document.addEventListener("visibilitychange", () => {
  if (document.visibilityState === "visible") refreshExamplesIfStale();
});
window.addEventListener("focus", refreshExamplesIfStale);

errorIndicator?.addEventListener("click", () => toggleErrorModal(true));
errorLogClose?.addEventListener("click", () => toggleErrorModal(false));
errorLogBackdrop?.addEventListener("click", () => toggleErrorModal(false));
window.addEventListener("error", (event) => {
  recordError("Runtime", event.message ?? "Unknown error");
});
window.addEventListener("unhandledrejection", (event) => {
  recordError("Promise", getErrorMessage(event.reason));
});

function requestTestRun(mode = "all") {
  if (!socket || socket.readyState !== WebSocket.OPEN) {
    pushStatusItem("Cannot run tests: socket disconnected.");
    return;
  }

  const disabledTests = disabledTestsInput ? disabledTestsInput.value : "";
  const includeExamples = includeExamplesToggle ? includeExamplesToggle.checked : false;
  const parallel = parallelTestsToggle ? parallelTestsToggle.checked : true;

  socket.send(
    JSON.stringify({
      type: "run-tests",
      mode,
      disabledTests,
      includeExamples,
      parallel
    })
  );
}

function requestSingleTestRun(targetId) {
  if (!selectedTestName) {
    pushStatusItem("No test selected.");
    return;
  }
  if (!socket || socket.readyState !== WebSocket.OPEN) {
    pushStatusItem("Cannot run test: socket disconnected.");
    return;
  }

  const disabledTests = disabledTestsInput ? disabledTestsInput.value : "";

  // Clear log and show progress immediately
  clearTestLog();
  appendTestLine(`▶ Running single test: ${selectedTestName} (${targetId})`, "stdout");

  socket.send(
    JSON.stringify({
      type: "run-tests",
      mode: "all",
      targetId,
      testName: selectedTestName,
      disabledTests
    })
  );
  
  // Switch to result tab to see output
  setInspectorTab("result");
}

function requestStopTests() {
  if (!socket || socket.readyState !== WebSocket.OPEN) {
    pushStatusItem("Cannot stop tests: socket disconnected.");
    return;
  }

  socket.send(
    JSON.stringify({
      type: "stop-tests"
    })
  );
}

function requestBuildCommand(command = "build", targetId) {
  if (!socket || socket.readyState !== WebSocket.OPEN) {
    pushStatusItem("Cannot run build command: socket disconnected.");
    return;
  }

  socket.send(
    JSON.stringify({
      type: "run-build",
      command,
      targetId
    })
  );
}

function handleTestRunStarted(event) {
  latestRunId = event.runId;
  lastTestTargetLabel = event.targetLabel;
  setTestStatus(`Running (${event.mode})`, "is-running", event.targetLabel);
  startTestTimer(event.lastDurationMs);
  expectedCaseCount = Number.isFinite(event.lastCaseCount) && event.lastCaseCount > 0 ? event.lastCaseCount : null;
  setTestButtonsDisabled(true);
  clearTestLog();
  allTestLogLines = [];
  
  if (testErrorsSummary) {
    testErrorsSummary.hidden = false;
    testErrorsSummary.className = "test-errors-summary is-running";
  }
  if (testErrorsLog) {
    testErrorsLog.innerHTML = '<div class="terminal-line">Running tests...</div>';
  }
  if (copyTestErrorsBtn) copyTestErrorsBtn.hidden = true;
  
  appendTestLine(`▶ [${event.targetLabel}] Running tests (${event.mode})`, "stdout");
  resetTestCases();
}

function handleBuildRunStarted(event) {
  latestBuildRunId = event.runId;
  lastBuildTargetLabel = event.targetLabel;
  setBuildStatus(`Running ${event.command}`, "is-running", event.targetLabel);
  setBuildButtonsDisabled(true);
  clearBuildLog();
  allBuildLogLines = [];
  appendBuildLine(`▶ [${event.targetLabel}] ${event.command} started`, "stdout");
}

function handleTestRunOutput(event) {
  if (!latestRunId || event.runId !== latestRunId) return;
  appendTestLine(event.line, event.stream);
}

function handleBuildRunOutput(event) {
  if (!latestBuildRunId || event.runId !== latestBuildRunId) return;
  appendBuildLine(event.line, event.stream);
}

function handleTestRunCompleted(event) {
  if (!latestRunId || event.runId !== latestRunId) return;
  const duration = (event.durationMs / 1000).toFixed(1);
  const status = event.success ? "passed" : "failed";
  lastTestTargetLabel = event.targetLabel;
  stopTestTimer(event.durationMs, event.success);
  setTestStatus(`${status} in ${duration}s`, event.success ? "is-success" : "is-failure", event.targetLabel);
  appendTestLine(
    `● [${event.targetLabel}] Test run finished (exit ${event.exitCode ?? "unknown"}) in ${duration}s`,
    event.success ? "stdout" : "stderr"
  );
  setTestButtonsDisabled(false);
  latestRunId = null;
  updateSummaryText(event.success ? "Suite passed" : "Suite has failures");
  updateTestErrorSummary();
  loadTestFileTree({ silent: true });
}

function handleBuildRunCompleted(event) {
  if (!latestBuildRunId || event.runId !== latestBuildRunId) return;
  const duration = (event.durationMs / 1000).toFixed(1);
  const status = event.success ? "success" : "failed";
  lastBuildTargetLabel = event.targetLabel;
  setBuildStatus(`${status} in ${duration}s`, event.success ? "is-success" : "is-failure", event.targetLabel);
  appendBuildLine(
    `● [${event.targetLabel}] ${event.command} finished (exit ${event.exitCode ?? "unknown"}) in ${duration}s`,
    event.success ? "stdout" : "stderr"
  );
  setBuildButtonsDisabled(false);
  latestBuildRunId = null;

  if (isBuildingAndTesting) {
    const success = event.success;
    isBuildingAndTesting = false;
    if (success) {
      pushStatusItem("Build successful, starting tests…");
      requestTestRun("all");
    } else {
      pushStatusItem("Build failed, skipping tests.");
    }
  }
}

function handleTestRunError(event) {
  lastTestTargetLabel = event.targetLabel;
  stopTestTimer(null, false);
  setTestStatus("error", "is-failure", event.targetLabel);
  appendTestLine(`⚠ [${event.targetLabel}] ${event.message}`, "stderr");
  setTestButtonsDisabled(false);
  latestRunId = null;
  updateTestErrorSummary();
}

function handleBuildRunError(event) {
  isBuildingAndTesting = false;
  lastBuildTargetLabel = event.targetLabel;
  setBuildStatus("error", "is-failure", event.targetLabel);
  appendBuildLine(`⚠ [${event.targetLabel}] ${event.message}`, "stderr");
  setBuildButtonsDisabled(false);
  latestBuildRunId = null;
}

function handleExampleRunStarted(event) {
  // Track EVERY run, not just the selected example's: the dock has to show
  // apps whose page you are not looking at.
  activeExampleRuns.set(event.runId, {
    runId: event.runId,
    exampleId: event.exampleId,
    entry: event.entry,
    mode: event.mode,
    targetId: event.targetId,
    targetLabel: event.targetLabel,
    actionId: event.actionId,
    actionLabel: event.actionLabel,
    startedAt: Date.parse(event.timestamp) || Date.now(),
    lines: []
  });
  if (pendingExampleRunId && pendingExampleRunId === event.exampleId) {
    pendingExampleRunId = null;
  }
  renderRunningDock();
  if (!isExampleEventRelevant(event.exampleId, event.entry)) {
    return;
  }
  activeExampleRunId = event.runId;
  exampleRunActive = true;
  exampleWatchActive = event.mode === "watch";
  activeExampleActionId = event.actionId ?? null;
  lastExampleTargetLabel = event.targetLabel;
  const label =
    event.mode === "watch"
      ? "watching"
      : event.mode === "build"
        ? "building"
        : event.mode === "action"
          ? event.actionLabel ?? "running action"
          : "running";
  setExampleStatus(label, "is-running", event.targetLabel);
  clearExampleOutput();
  if (exampleOutput) exampleOutput.innerHTML = "";   // no placeholder line under a live run
  allExampleLogLines = [];
  appendExampleOutput(
    `▶ [${event.targetLabel}] ${label} ${event.entry}`,
    "stdout"
  );
  if (event.mode === "build") {
    setExampleArtifactsPending(event.targetLabel);
  }
  updateExampleButtons();
}

function handleExampleRunOutput(event) {
  // Keep a capped per-run backlog so opening a background app from the dock
  // shows its recent output instead of an empty terminal.
  const run = activeExampleRuns.get(event.runId);
  if (run) {
    run.lines.push({ text: event.line, stream: event.stream });
    if (run.lines.length > RUN_LOG_LIMIT) run.lines.splice(0, run.lines.length - RUN_LOG_LIMIT);
  }
  if (!exampleRunLines.has(event.runId)) exampleRunLines.set(event.runId, []);
  exampleRunLines.get(event.runId).push({ text: event.line, stream: event.stream });
  if (event.runId !== activeExampleRunId || !isExampleEventRelevant(event.exampleId, event.entry)) {
    return;
  }
  appendExampleOutput(event.line, event.stream);
  // Under `rae watch` a failed rebuild keeps the previous app running and
  // never reaches the app-started event that takes the bar down, so the
  // supervisor's own failure line is the signal here.
  if (event.line.startsWith("rae watch: build failed")) clearBuildProgressBar();
}

function formatBuildTiming(t) {
  if (!t) return "";
  const s = (ms) => `${(ms / 1000).toFixed(1)}s`;
  const lines = t.lines ? ` · ${Number(t.lines).toLocaleString()} lines` : "";
  const kloc = t.msPerKloc ? ` · ${(t.msPerKloc / 1000).toFixed(2)} s/kloc` : "";
  return `build ${s(t.totalMs ?? t.buildMs ?? 0)} (emit ${s(t.emitMs ?? 0)}, cc ${s(t.ccMs ?? 0)})${lines}${kloc}`;
}

function handleExampleBuildTiming(event) {
  exampleBuildTimings.set(event.runId, event);
  if (event.exampleId) {
    exampleBuildStats[event.exampleId] = {
      buildMs: event.totalMs,
      msPerKloc: event.msPerKloc,
      lines: event.lines,
      projectLines: event.projectLines,
      emitMs: event.emitMs,
      ccMs: event.ccMs,
      targetId: event.targetId,
      timestamp: event.timestamp
    };
  }
  renderExampleBuildStat();
  if (event.runId !== activeExampleRunId || !isExampleEventRelevant(event.exampleId, event.entry)) {
    return;
  }
  appendExampleOutput(`⏱ ${formatBuildTiming(event)}`, "stdout");
}

// The compiler's build-progress estimate, drawn in the status chip the same
// way the compiler draws it on a terminal (compiler/src/progress.h): a
// twenty-cell bar of dots and the phase name. Only for the selected run; the
// app-started event that follows replaces it with "running".
const BUILD_PROGRESS_PHASES = {
  load: "loading modules",
  sema: "sema",
  emit: "emitting C",
  cc: "compiling C"
};

// The build progress lives in the terminal pane — the devtools' "CLI part" —
// as a real bar pinned above the output, not as text in a status chip. It
// appears on the first progress event of the selected run and is removed the
// moment the app starts (or the run ends), so the pane is plain output again.
function handleExampleBuildProgress(event) {
  if (event.runId !== activeExampleRunId || !isExampleEventRelevant(event.exampleId, event.entry)) {
    return;
  }
  const phase = BUILD_PROGRESS_PHASES[event.phase] ?? event.phase;
  renderBuildProgressBar(event.fraction, phase);
}

function renderBuildProgressBar(fraction, phase) {
  const wrapper = exampleOutput?.parentElement;
  if (!wrapper) return;
  let bar = wrapper.querySelector(".build-progress");
  if (!bar) {
    bar = document.createElement("div");
    bar.className = "build-progress";
    bar.innerHTML =
      `<div class="build-progress__track"><div class="build-progress__fill"></div></div>` +
      `<span class="build-progress__label"></span>`;
    wrapper.insertBefore(bar, exampleOutput);
  }
  // Never full before the build is done — the compiler caps its own estimate
  // at 97% for the same reason.
  const percent = Math.min(97, Math.max(2, Math.round(fraction * 100)));
  bar.querySelector(".build-progress__fill").style.width = `${percent}%`;
  bar.querySelector(".build-progress__label").textContent = `building — ${phase}`;
}

function clearBuildProgressBar() {
  const bar = exampleOutput?.parentElement?.querySelector(".build-progress");
  if (bar) bar.remove();
}

function handleExampleAppStarted(event) {
  exampleAppStartedAt.set(event.runId, Date.parse(event.timestamp) || Date.now());
  if (event.runId !== activeExampleRunId || !isExampleEventRelevant(event.exampleId, event.entry)) {
    return;
  }
  clearBuildProgressBar();
  setExampleStatus("running", "is-running", lastExampleTargetLabel);
}

// "Last build …" line under the example title. Empty until a build of the
// selected example has been recorded (this session or an earlier one).
function renderExampleBuildStat() {
  const el = document.getElementById("example-build-stat");
  if (!el) return;
  const example = getSelectedExample();
  const stat = example ? exampleBuildStats[example.id] : null;
  if (!stat) {
    el.hidden = true;
    el.textContent = "";
    return;
  }
  const when = stat.timestamp ? new Date(stat.timestamp).toLocaleString() : "";
  el.hidden = false;
  el.textContent = `Last ${formatBuildTiming(stat)}${stat.profile ? ` · ${stat.profile}` : ""}${when ? ` · ${when}` : ""}`;
}

async function loadExampleBuildStats() {
  try {
    const res = await fetch("/api/stats/example-builds", { cache: "no-store" });
    if (res.ok) exampleBuildStats = await res.json();
  } catch (_) {
    /* stats are decoration; the page works without them */
  }
  renderExampleBuildStat();
}

function handleExampleRunCompleted(event) {
  activeExampleRuns.delete(event.runId);
  exampleRunExitCodes.set(event.runId, event.exitCode ?? null);
  if (event.runId === activeExampleRunId) clearBuildProgressBar();
  // Keep the timing markers until the batch loop has read them; the map is
  // tiny and cleared by the next Run-all.
  if (pendingExampleRunId && pendingExampleRunId === event.exampleId) {
    pendingExampleRunId = null;
  }
  renderRunningDock();
  if (event.runId !== activeExampleRunId || !isExampleEventRelevant(event.exampleId, event.entry)) {
    return;
  }
  const duration = (event.durationMs / 1000).toFixed(1);
  lastExampleTargetLabel = event.targetLabel;
  appendExampleOutput(
    `● [${event.targetLabel}] ${event.mode === "watch" ? "watch" : event.mode === "build" ? "build" : "run"} finished (exit ${
      event.exitCode ?? "unknown"
    }) in ${duration}s`,
    event.success ? "stdout" : "stderr"
  );
  // A stress case: say what the run PROVED, under the output, the same way
  // stress/run.sh prints it. A FIXED? is a call to action, not an error.
  const stressExample = getSelectedExample();
  if (stressExample?.stress && event.mode === "run") {
    const verdict = computeStressVerdict(
      stressExample.stress,
      event.exitCode ?? null,
      exampleRunLines.get(event.runId) ?? [],
      exampleAppStartedAt.has(event.runId)
    );
    appendExampleOutput(`◆ ${verdict.line}`, verdict.kind === "fixed" ? "stderr" : "stdout");
    renderStressVerdictLine(verdict);
  }
  const label =
    event.mode === "watch"
      ? event.success
        ? "watch stopped"
        : "watch failed"
      : event.mode === "build"
        ? event.success
          ? "build complete"
          : "build failed"
        : event.mode === "action"
          ? event.success
            ? event.actionLabel ?? "action complete"
            : `${event.actionLabel ?? "action"} failed`
          : event.success
            ? "passed"
            : "failed";
  setExampleStatus(label, event.success ? "is-success" : "is-failure", event.targetLabel);
  exampleRunActive = false;
  exampleWatchActive = false;
  activeExampleActionId = null;
  if (event.mode === "action" && event.success) {
    const exampleId = event.exampleId ?? getSelectedExample()?.id ?? null;
    if (exampleId) {
      markExampleDownloadSelection(exampleId, event.actionId);
    }
    loadExampleDownloads(event.exampleId ?? getSelectedExample()?.id ?? null);
  }
  updateExampleButtons();
  activeExampleRunId = null;
}

function handleExampleRunError(event) {
  activeExampleRuns.delete(event.runId);
  if (pendingExampleRunId && pendingExampleRunId === event.exampleId) {
    pendingExampleRunId = null;
  }
  renderRunningDock();
  if (!isExampleEventRelevant(event.exampleId, event.entry)) {
    return;
  }
  lastExampleTargetLabel = event.targetLabel;
  setExampleStatus("error", "is-failure", event.targetLabel);
  appendExampleOutput(`⚠ [${event.targetLabel}] ${event.message}`, "stderr");
  exampleRunActive = false;
  exampleWatchActive = false;
  activeExampleActionId = null;
  updateExampleButtons();
  activeExampleRunId = null;
}

// --- Running-apps dock -----------------------------------------------------
// The server can now hold several example processes at once. This roster is
// the client's mirror of that, plus the fixed overlay that keeps them visible
// and controllable from any tab.

const runningDock = document.getElementById("running-dock");
const runningDockToggle = document.getElementById("running-dock-toggle");
const runningDockChevron = document.getElementById("running-dock-chevron");
const runningDockCount = document.getElementById("running-dock-count");
const runningDockList = document.getElementById("running-dock-list");
const runningDockStopAll = document.getElementById("running-dock-stop-all");
let runningDockTicker = null;

// Authoritative roster from the server. Reconciled rather than replaced so a
// run's buffered output survives (and so a run we already know about doesn't
// lose its lines every time some other app starts or stops).
function handleExampleRuns(event) {
  const incoming = Array.isArray(event.runs) ? event.runs : [];
  const seen = new Set();
  incoming.forEach((summary) => {
    seen.add(summary.runId);
    const existing = activeExampleRuns.get(summary.runId);
    if (existing) {
      Object.assign(existing, summary);
    } else {
      activeExampleRuns.set(summary.runId, { ...summary, lines: [] });
    }
  });
  [...activeExampleRuns.keys()].forEach((runId) => {
    if (!seen.has(runId)) activeExampleRuns.delete(runId);
  });
  syncSelectedRunState();
  renderRunningDock();
}

function findRunForExample(example) {
  if (!example) return null;
  for (const run of activeExampleRuns.values()) {
    if (isExampleRunForExample(run, example)) return run;
  }
  return null;
}

function isExampleRunForExample(run, example) {
  if (run.exampleId && example.id === run.exampleId) return true;
  if (run.exampleId) return false;
  if (example.entry === run.entry) return true;
  if (example.targetEntries) return Object.values(example.targetEntries).includes(run.entry);
  return false;
}

// Re-derive the example page's run state from the roster. Left alone while a
// start request for the selected example is still in flight, so the
// optimistic "Starting…" state isn't stomped by an unrelated roster update.
function syncSelectedRunState() {
  const example = getSelectedExample();
  if (!example) {
    activeExampleRunId = null;
    exampleRunActive = false;
    exampleWatchActive = false;
    return;
  }
  if (pendingExampleRunId === example.id) return;
  const run = findRunForExample(example);
  activeExampleRunId = run ? run.runId : null;
  exampleRunActive = Boolean(run);
  exampleWatchActive = run ? run.mode === "watch" : false;
  activeExampleActionId = run?.actionId ?? null;
  updateExampleButtons();
}

// Point the example page at whatever the newly selected example is doing:
// re-derive the buttons/status from the roster and show that run's output
// (or a clean terminal when it isn't running).
function adoptSelectedExampleRun() {
  const example = getSelectedExample();
  if (!example) return;
  const run = findRunForExample(example);
  syncSelectedRunState();
  if (run) {
    replayExampleRunOutput(run);
    setExampleStatus(
      run.mode === "watch" ? "watching" : run.mode === "action" ? run.actionLabel ?? "action" : "running",
      "is-running",
      run.targetLabel
    );
  } else if (pendingExampleRunId !== example.id) {
    clearExampleOutput();
    allExampleLogLines = [];
  }
  renderRunningDock();
}

function renderRunningDock() {
  if (!runningDock || !runningDockList) return;
  const runs = [...activeExampleRuns.values()].sort((a, b) => b.startedAt - a.startedAt);
  runningDock.hidden = runs.length === 0;
  if (!runs.length) {
    runningDockList.innerHTML = "";
    stopRunningDockTicker();
    return;
  }
  const watching = runs.filter((run) => run.mode === "watch").length;
  runningDockCount.textContent =
    `${runs.length} running` + (watching ? ` · ${watching} watching` : "");

  runningDockList.innerHTML = "";
  const fragment = document.createDocumentFragment();
  runs.forEach((run) => {
    const example = run.exampleId ? examples.find((ex) => ex.id === run.exampleId) : null;
    const item = document.createElement("li");
    item.className = "running-dock__item";
    if (example && example.id === selectedExampleId) item.classList.add("is-selected");

    const row = document.createElement("div");
    row.className = "running-dock__row";
    const mode = document.createElement("span");
    mode.className = `running-dock__mode${run.mode === "watch" ? " is-watch" : ""}`;
    mode.textContent = run.mode === "action" ? run.actionLabel ?? "action" : run.mode;
    const name = document.createElement("span");
    name.className = "running-dock__name";
    const num = example ? exampleNumber(example) : null;
    const label = example ? formatExampleName(example.name) : run.entry;
    name.textContent = num ? `${num} ${label}` : label;
    name.title = run.entry;
    row.append(mode, name);

    // Target + uptime share the action row rather than the title row: example
    // names are long enough that competing for the same line truncated them
    // to a couple of useless characters.
    const actions = document.createElement("div");
    actions.className = "running-dock__actions";
    const meta = document.createElement("span");
    meta.className = "running-dock__meta";
    meta.textContent = `${run.targetLabel} · ${formatRunUptime(run.startedAt)}`;
    actions.appendChild(meta);
    if (example) {
      const open = document.createElement("button");
      open.type = "button";
      open.textContent = "Open";
      open.addEventListener("click", () => openExampleRun(run, example));
      actions.appendChild(open);
    }
    const restart = document.createElement("button");
    restart.type = "button";
    restart.textContent = "Restart";
    restart.addEventListener("click", () => restartExampleRun(run, example));
    const stop = document.createElement("button");
    stop.type = "button";
    stop.className = "is-danger";
    stop.textContent = "Stop";
    stop.addEventListener("click", () => stopExampleRunById(run.runId));
    actions.append(restart, stop);

    item.append(row, actions);
    fragment.appendChild(item);
  });
  runningDockList.appendChild(fragment);
  startRunningDockTicker();
}

function formatRunUptime(startedAt) {
  const seconds = Math.max(0, Math.round((Date.now() - startedAt) / 1000));
  if (seconds < 60) return `${seconds}s`;
  const minutes = Math.floor(seconds / 60);
  if (minutes < 60) return `${minutes}m ${seconds % 60}s`;
  return `${Math.floor(minutes / 60)}h ${minutes % 60}m`;
}

// Only the uptime text needs the tick, so refresh the labels in place rather
// than rebuilding the list (which would drop focus and thrash listeners).
function startRunningDockTicker() {
  if (runningDockTicker) return;
  runningDockTicker = setInterval(() => {
    const runs = [...activeExampleRuns.values()].sort((a, b) => b.startedAt - a.startedAt);
    const metas = runningDockList?.querySelectorAll(".running-dock__meta") ?? [];
    runs.forEach((run, index) => {
      if (metas[index]) metas[index].textContent = `${run.targetLabel} · ${formatRunUptime(run.startedAt)}`;
    });
  }, 1000);
}

function stopRunningDockTicker() {
  if (!runningDockTicker) return;
  clearInterval(runningDockTicker);
  runningDockTicker = null;
}

// Jump to a background app's control page: switch to whichever collection tab
// owns it, select it, and replay its buffered output so the terminal isn't
// blank for an app that has been running for minutes.
function openExampleRun(run, example) {
  // Featured is skipped here: it is a shortcut, not where an example lives, and
  // jumping a running app to it would lose the category context.
  const collection =
    Object.keys(EXAMPLE_COLLECTIONS)
      .filter((key) => key !== "featured")
      .find((key) => exampleBelongsToCollection(example, key)) ??
    "examples";
  selectedExampleId = example.id;
  selectedExampleFile = example.files?.[0]?.path ?? null;
  setActiveView(collection);
  renderExampleList();
  renderExampleDetail();
  if (selectedExampleFile) loadExampleSource(selectedExampleFile);
  replayExampleRunOutput(run);
  syncSelectedRunState();
  setExampleStatus(run.mode === "watch" ? "watching" : "running", "is-running", run.targetLabel);
}

function replayExampleRunOutput(run) {
  clearExampleOutput();
  allExampleLogLines = [];
  if (!run?.lines?.length) return;
  if (exampleOutput) exampleOutput.innerHTML = "";
  run.lines.forEach((line) => appendExampleOutput(line.text, line.stream));
}

async function restartExampleRun(run, example) {
  if (example) {
    openExampleRun(run, example);
    // Restart on the target the run is actually using, not whatever the global
    // dropdown happens to say — otherwise restarting a background app can
    // silently move it to a different target.
    await triggerExampleRun("restart", run.targetId);
    return;
  }
  // No example record (entry-only run) — nothing to re-issue from, so just
  // stop it rather than pretend a restart happened.
  await stopExampleRunById(run.runId);
}

async function stopExampleRunById(runId) {
  try {
    await fetch("/api/examples/stop", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ runId })
    });
  } catch (error) {
    recordError("Example run", getErrorMessage(error));
  }
  activeExampleRuns.delete(runId);
  syncSelectedRunState();
  renderRunningDock();
}

runningDockToggle?.addEventListener("click", () => {
  const collapsed = runningDock.classList.toggle("is-collapsed");
  runningDockToggle.setAttribute("aria-expanded", String(!collapsed));
  if (runningDockChevron) runningDockChevron.textContent = collapsed ? "▸" : "▾";
});

runningDockStopAll?.addEventListener("click", () => stopAllExampleRuns());

async function stopAllExampleRuns() {
  if (activeWasmWebAppModule?._rae_browser_request_stop) {
    activeWasmWebAppModule._rae_browser_request_stop();
    await new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)));
  }
  activeWasmWebAppModule = null;
  try {
    // No runId = stop everything, which is exactly what this control means.
    await Promise.all([
      fetch("/api/examples/stop", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: "{}"
      }),
      fetch("/api/examples/web-app", { method: "DELETE" })
    ]);
  } catch (error) {
    recordError("Example run", getErrorMessage(error));
  }
  activeExampleRuns.clear();
  syncSelectedRunState();
  setExampleStatus("Idle", "", null);
  updateExampleButtons();
  renderRunningDock();
}

function setTestStatus(label, modifierClass, targetLabel) {
  testStatusChip.textContent = targetLabel ? `${label} · ${targetLabel}` : label;
  testStatusChip.classList.remove("is-running", "is-success", "is-failure");
  if (modifierClass) {
    testStatusChip.classList.add(modifierClass);
  }
}

// --- Test-run elapsed timer (#846) -----------------------------------------
// A big count-up readout while a run is in flight; freezes at the run's real
// duration when it finishes. Driven by the same run-started/completed events as
// the status chip, so it works for dashboard AND agent/CLI runs (the log
// tailer bridges those in as external runs).
let testTimerInterval = null;
let testTimerStart = 0;
// The last recorded run's duration (from the run-started event, which the
// server reads out of the metrics log) — shown after the live elapsed time as
// "elapsed / last" so the reader knows what to expect. It is an expectation,
// not a bound: a run may well finish earlier or later.
let testTimerLastMs = null;

function formatElapsed(ms) {
  const totalSeconds = ms / 1000;
  if (totalSeconds < 60) return `${totalSeconds.toFixed(1)}s`;
  const minutes = Math.floor(totalSeconds / 60);
  const seconds = Math.floor(totalSeconds % 60);
  return `${minutes}:${String(seconds).padStart(2, "0")}`;
}

function setTestTimerText(ms, withEstimate = false) {
  if (!testTimer) return;
  const elapsed = formatElapsed(ms);
  if (withEstimate && Number.isFinite(testTimerLastMs) && testTimerLastMs > 0) {
    testTimer.innerHTML = "";
    testTimer.append(elapsed);
    const estimate = document.createElement("span");
    estimate.className = "run-timer__estimate";
    estimate.title = "Duration of the last recorded test run — what to expect, not a limit";
    estimate.textContent = ` / last ${formatElapsed(testTimerLastMs)}`;
    testTimer.append(estimate);
    return;
  }
  testTimer.textContent = elapsed;
}

function startTestTimer(lastDurationMs = null) {
  if (!testTimer) return;
  if (testTimerInterval) clearInterval(testTimerInterval);
  testTimerStart = Date.now();
  testTimerLastMs = Number.isFinite(lastDurationMs) ? lastDurationMs : null;
  testTimer.dataset.state = "running";
  setTestTimerText(0, true);
  testTimerInterval = setInterval(() => {
    setTestTimerText(Date.now() - testTimerStart, true);
  }, 100);
}

// finalMs: the run's authoritative duration from the completed event. success:
// true/false to color the frozen readout; null leaves it neutral (e.g. error).
function stopTestTimer(finalMs, success) {
  if (!testTimer) return;
  if (testTimerInterval) { clearInterval(testTimerInterval); testTimerInterval = null; }
  const ms = Number.isFinite(finalMs) ? finalMs : (testTimerStart ? Date.now() - testTimerStart : 0);
  setTestTimerText(ms);
  testTimer.dataset.state = success === true ? "success" : success === false ? "failure" : "idle";
}

function clearTestLog() {
  if (!testLog) return;
  testLog.innerHTML = "";
  testLineClassifier.reset();
}

function clearBuildLog() {
  if (!buildLog) return;
  buildLog.innerHTML = "";
  buildLineClassifier.reset();
}

function appendTestLine(text, stream = "stdout") {
  if (!testLog) return;
  allTestLogLines.push({ text, stream });
  const lineEl = document.createElement("div");
  lineEl.className = `terminal-line ${testLineClassifier.classify(text, stream)}`;
  lineEl.textContent = text;
  testLog.appendChild(lineEl);
  testLog.scrollTop = testLog.scrollHeight;
}

function updateTestErrorSummary() {
  if (!testErrorsLog || !testErrorsSummary) return;
  
  const errorIndices = [];
  const errorPatterns = [
    /\bFAIL:/,
    /\berror:/,
    /\bwarning:/,
    /\bActual:/,
    /\bExpected:/,
    /\.rae:\d+:\d+:/
  ];

  allTestLogLines.forEach((line, index) => {
    if (line.stream === "stderr" || errorPatterns.some(p => p.test(line.text))) {
      errorIndices.push(index);
    }
  });

  if (errorIndices.length === 0) {
    testErrorsSummary.hidden = false;
    testErrorsSummary.className = "test-errors-summary is-success";
    testErrorsLog.innerHTML = '<div class="terminal-line">All tests passing!</div>';
    if (copyTestErrorsBtn) copyTestErrorsBtn.hidden = true;
    return;
  }

  testErrorsSummary.hidden = false;
  testErrorsSummary.className = "test-errors-summary is-failure";
  if (copyTestErrorsBtn) copyTestErrorsBtn.hidden = false;
  testErrorsLog.innerHTML = "";
  
  const contextRange = 2;
  const mergedIndices = new Set();
  
  errorIndices.forEach(idx => {
    for (let i = Math.max(0, idx - contextRange); i <= Math.min(allTestLogLines.length - 1, idx + contextRange); i++) {
      mergedIndices.add(i);
    }
  });

  const sortedIndices = Array.from(mergedIndices).sort((a, b) => a - b);
  let lastIdx = -1;
  const summaryClassifier = makeStreamClassifier();

  sortedIndices.forEach(idx => {
    if (lastIdx !== -1 && idx > lastIdx + 1) {
      const sep = document.createElement("div");
      sep.className = "terminal-line terminal-line--sep";
      sep.textContent = "---";
      testErrorsLog.appendChild(sep);
      summaryClassifier.reset();
    }

    const line = allTestLogLines[idx];
    const lineEl = document.createElement("div");
    lineEl.className = `terminal-line ${summaryClassifier.classify(line.text, line.stream)}`;
    lineEl.textContent = line.text;
    testErrorsLog.appendChild(lineEl);
    lastIdx = idx;
  });

  testErrorsLog.scrollTop = 0;
}

function appendBuildLine(text, stream = "stdout") {
  if (!buildLog) return;
  allBuildLogLines.push({ text, stream });
  const lineEl = document.createElement("div");
  lineEl.className = `terminal-line ${buildLineClassifier.classify(text, stream)}`;
  lineEl.textContent = text;
  buildLog.appendChild(lineEl);
  buildLog.scrollTop = buildLog.scrollHeight;
}

function setTestButtonsDisabled(disabled) {
  runTestsBtn.disabled = disabled;
  if (runTestLiveBtn) runTestLiveBtn.disabled = disabled;
  if (runTestCompiledBtn) runTestCompiledBtn.disabled = disabled;
}

function setBuildButtonsDisabled(disabled) {
  buildBtn.disabled = disabled;
  cleanBtn.disabled = disabled;
  rebuildBtn.disabled = disabled;
  if (buildTestBtn) buildTestBtn.disabled = disabled;
}

function handleServerInfo(event) {
  if (currentBuildVersion && currentBuildVersion !== event.version) {
    window.location.reload();
    return;
  }

  currentBuildVersion = event.version;
  defaultTargetId = event.defaultTargetId;
  initializeTargets(event.targets ?? []);
  exampleCategories = event.exampleCategories ?? [];
  
  if (testStatusChip) setTestStatus("Idle", "", null);
  if (buildStatusChip) setBuildStatus("Idle", "", null);
  if (exampleStatusChip) setExampleStatus("Idle", "", null);
}

function handleTestCase(event) {
  if (!latestRunId || event.runId !== latestRunId) return;
  testCases.set(event.case.name, { ...event.case, timestamp: event.timestamp });
  recomputeSummaryCounts();
  renderTestList();
  renderTestDetail();
  updateSummaryText();
}

function handleTestSummary(event) {
  if (!latestRunId || event.runId !== latestRunId) return;
  summaryCounts = { passed: event.passed, failed: event.failed };
  expectedCaseCount = null;
  updateSummaryText("Final summary");
}

function resetTestCases() {
  testCases = new Map();
  summaryCounts = { passed: 0, failed: 0 };
  selectedTestName = null;
  selectedTestFile = null;
  updateSummaryText("Running…");
  renderTestList();
  renderTestDetail();
  loadSelectedTestSource();
}

setupCopyButton(copyTestLogBtn, () => {
  // From the recorded run rather than the DOM — same lines, and it keeps
  // working if the pane is ever cleared or re-rendered mid-run.
  const lines = allTestLogLines.map((line) => line.text.trimEnd());
  return lines.join("\n").trim() || "No test output yet.";
});

setupCopyButton(copyTestErrorsBtn, () => {
  const lines = Array.from(testErrorsLog?.querySelectorAll(".terminal-line") ?? []).map((line) =>
    line.textContent?.trimEnd() ?? ""
  );
  return lines.join("\n").trim() || "No errors to copy.";
});

setupCopyButton(copyBuildLogBtn, () => {
  // The recorded run, for the same reason as the test log above.
  const lines = allBuildLogLines.map((line) => line.text.trimEnd());
  return lines.join("\n").trim() || "No build output yet.";
});

function getFilteredBuildLog() {
  const errorIndices = [];
  const errorPatterns = [
    /\berror:/,
    /\bwarning:/,
    /\.rae:\d+:\d+:/
  ];

  allBuildLogLines.forEach((line, index) => {
    if (line.stream === "stderr" || errorPatterns.some(p => p.test(line.text))) {
      errorIndices.push(index);
    }
  });

  if (errorIndices.length === 0) return "No build errors or warnings found.";

  const contextRange = 2;
  const mergedIndices = new Set();
  errorIndices.forEach(idx => {
    for (let i = Math.max(0, idx - contextRange); i <= Math.min(allBuildLogLines.length - 1, idx + contextRange); i++) {
      mergedIndices.add(i);
    }
  });

  const sortedIndices = Array.from(mergedIndices).sort((a, b) => a - b);
  let lastIdx = -1;
  const result = [];

  sortedIndices.forEach(idx => {
    if (lastIdx !== -1 && idx > lastIdx + 1) {
      result.push("---");
    }
    result.push(allBuildLogLines[idx].text);
    lastIdx = idx;
  });

  return result.join("\n");
}

setupCopyButton(copyBuildErrorsBtn, () => getFilteredBuildLog());

function getFilteredExampleLog() {
  const errorIndices = [];
  const errorPatterns = [
    /\berror:/,
    /\bwarning:/,
    /\.rae:\d+:\d+:/
  ];

  allExampleLogLines.forEach((line, index) => {
    if (line.stream === "stderr" || errorPatterns.some(p => p.test(line.text))) {
      errorIndices.push(index);
    }
  });

  if (errorIndices.length === 0) return "No example errors or warnings found.";

  const contextRange = 2;
  const mergedIndices = new Set();
  errorIndices.forEach(idx => {
    for (let i = Math.max(0, idx - contextRange); i <= Math.min(allExampleLogLines.length - 1, idx + contextRange); i++) {
      mergedIndices.add(i);
    }
  });

  const sortedIndices = Array.from(mergedIndices).sort((a, b) => a - b);
  let lastIdx = -1;
  const result = [];

  sortedIndices.forEach(idx => {
    if (lastIdx !== -1 && idx > lastIdx + 1) {
      result.push("---");
    }
    result.push(allExampleLogLines[idx].text);
    lastIdx = idx;
  });

  return result.join("\n");
}

setupCopyButton(copyExampleOutputBtn, () => {
  const lines = Array.from(exampleOutput?.querySelectorAll(".terminal-line") ?? []).map((line) =>
    line.textContent?.trimEnd() ?? ""
  );
  return lines.join("\n").trim() || "No example output yet.";
});

setupCopyButton(copyExampleErrorsBtn, () => getFilteredExampleLog());

setupCopyButton(copyExamplePathBtn, () => {
  const example = getSelectedExample();
  const absolutePath = example?.absolutePath;
  if (!absolutePath) {
    throw new Error("No example selected, or its folder path is unavailable.");
  }
  return absolutePath;
});

setupCopyButton(copyNextStepsBtn, () => {
  if (!nextStepsList) return "No next steps available.";
  return Array.from(nextStepsList.querySelectorAll("li"))
    .map((item, index) => `${index + 1}. ${item.textContent?.trim() ?? ""}`)
    .join("\n");
});

setupCopyButton(copyTestSourceBtn, () => selectedTestSource || "No test source selected.");
inspectorTabs.forEach((tab) => {
  tab.addEventListener("click", () => {
    const tabName = tab.getAttribute("data-inspector-tab");
    if (tabName) {
      setInspectorTab(tabName);
    }
  });
});
setInspectorTab("result");

function setupCopyButton(button, getText) {
  if (!button) return;
  button.addEventListener("click", async () => {
    const text = getText();
    if (!text) {
      flashCopyState(button, "Nothing to copy");
      return;
    }
    try {
      await writeToClipboard(text);
      flashCopyState(button, "Copied");
    } catch (error) {
      console.error("Failed to copy", error);
      recordError("Clipboard", getErrorMessage(error));
      flashCopyState(button, "Copy failed");
    } finally {
      setTimeout(() => {
        flashCopyState(button, "", false);
      }, 1500);
    }
  });
}

async function writeToClipboard(text) {
  if (navigator.clipboard && navigator.clipboard.writeText) {
    await navigator.clipboard.writeText(text);
  } else {
    const textarea = document.createElement("textarea");
    textarea.value = text;
    textarea.style.position = "fixed";
    textarea.style.opacity = "0";
    document.body.appendChild(textarea);
    textarea.focus();
    textarea.select();
    document.execCommand("copy");
    document.body.removeChild(textarea);
  }
}

function flashCopyState(button, tooltip, copied = true) {
  if (tooltip) button.setAttribute("data-tooltip", tooltip);
  else button.removeAttribute("data-tooltip");
  button.classList.toggle("is-copied", copied);
}

function renderTestList() {
  if (!testList) return;
  testList.innerHTML = "";
  const entries = buildRenderableTests();
  if (!entries.length) {
    const empty = document.createElement("p");
    empty.className = "test-list-empty";
    empty.textContent = "No test files discovered.";
    testList.appendChild(empty);
    return;
  }

  const groups = groupTestCases(entries);
  for (const group of groups) {
    const section = document.createElement("section");
    section.className = "test-group";

    const heading = document.createElement("h3");
    heading.textContent = group.label;
    section.appendChild(heading);

    const body = document.createElement("div");
    body.className = "test-group-body";

    for (const testCase of group.tests) {
      const row = document.createElement("button");
      row.type = "button";
      row.className = "test-row";
      if (selectedTestName === testCase.name) {
        row.classList.add("selected");
      }
      row.addEventListener("click", () => {
        selectedTestName = testCase.name;
        selectedTestFile = knownTests.get(testCase.name)?.path ?? null;
        renderTestList();
        renderTestDetail();
        renderTestFilesList();
        loadSelectedTestSource();
      });

      const name = document.createElement("span");
      name.className = "name";
      name.textContent = testCase.name;

      const badge = document.createElement("span");
      badge.className = `badge ${testCase.status}`;
      badge.textContent = testCase.status === "pending" ? "pending" : testCase.status;

      row.appendChild(name);
      
      // Add history status if not currently passing
      if (testCase.status !== "pass") {
          const historyInfo = testHistory[testCase.name + ".rae"];
          if (historyInfo) {
              const histSpan = document.createElement("span");
              histSpan.className = "history-mini";
              if (historyInfo.last_passed_at.startsWith("1970")) {
                  histSpan.textContent = "Never passed";
                  histSpan.classList.add("history-never");
              } else {
                  const date = new Date(historyInfo.last_passed_at);
                  histSpan.textContent = "Last pass: " + date.toLocaleDateString();
              }
              row.appendChild(histSpan);
          }
      }

      row.appendChild(badge);
      body.appendChild(row);
    }

    section.appendChild(body);
    testList.appendChild(section);
  }
}

function buildRenderableTests() {
  const entries = [];
  for (const [name, info] of knownTests.entries()) {
    const testCase = testCases.get(name);
    entries.push({
      name,
      status: testCase?.status ?? "pending",
      details: testCase?.details,
      timestamp: testCase?.timestamp,
      path: info.path
    });
  }
  for (const [name, testCase] of testCases.entries()) {
    if (!knownTests.has(name)) {
      entries.push({ ...testCase });
    }
  }
  return entries;
}

function updateSummaryText(prefix) {
  if (summaryPassCount) summaryPassCount.textContent = String(summaryCounts.passed);
  if (summaryFailCount) summaryFailCount.textContent = String(summaryCounts.failed);
  if (testSummaryText) {
    const total = summaryCounts.passed + summaryCounts.failed;
    if (total === 0) {
      testSummaryText.textContent = prefix || "Not run yet";
    } else {
      // while a run counts up: how far it is, against the last whole run's case count
      const progress = expectedCaseCount
        ? ` · ${total} of ~${expectedCaseCount} cases`
        : "";
      testSummaryText.textContent = `${prefix ? `${prefix} · ` : ""}${summaryCounts.passed} passed, ${summaryCounts.failed} failed${progress}`;
    }
  }
}

function renderTestDetail() {
  if (!testDetail) return;
  testDetail.innerHTML = "";
  if (!selectedTestName) {
    const placeholder = document.createElement("p");
    placeholder.className = "detail-placeholder";
    placeholder.textContent = "Select a test to see details.";
    testDetail.appendChild(placeholder);
    return;
  }

  const testCase = testCases.get(selectedTestName);
  if (!testCase) {
    const missing = document.createElement("p");
    missing.className = "detail-placeholder";
    if (knownTests.has(selectedTestName)) {
      missing.textContent = "No run data for this test yet. Run the suite to populate results.";
    } else {
      missing.textContent = "No details available for this test yet.";
    }
    testDetail.appendChild(missing);
    return;
  }

  const header = document.createElement("header");
  const title = document.createElement("span");
  title.className = "detail-name";
  title.textContent = testCase.name;

  const badge = document.createElement("span");
  badge.className = `detail-badge ${testCase.status}`;
  badge.textContent = testCase.status === "pending" ? "pending" : testCase.status;

  header.appendChild(title);
  header.appendChild(badge);

  const meta = document.createElement("p");
  meta.className = "detail-meta";
  if (testCase.timestamp) {
    meta.textContent = `Updated ${new Date(testCase.timestamp).toLocaleTimeString()}`;
  } else {
    meta.textContent = "Waiting for more info…";
  }

  const body = document.createElement("div");
  body.className = "detail-body";
  body.textContent =
    testCase.details ||
    "No additional output provided. Diff viewer will appear here for future failures.";

  testDetail.appendChild(header);
  testDetail.appendChild(meta);
  testDetail.appendChild(body);
  
  // Also render history if selected
  renderTestHistory();
}

function renderTestHistory() {
  if (!testHistoryDetail) return;
  testHistoryDetail.innerHTML = "";
  if (!selectedTestName) {
    testHistoryDetail.innerHTML = '<p class="detail-placeholder">Select a test to see history.</p>';
    return;
  }

  const historyInfo = testHistory[selectedTestName + ".rae"];
  
  const container = document.createElement("div");
  container.className = "history-panel";
  
  const title = document.createElement("h3");
  title.textContent = "Test History";
  container.appendChild(title);

  if (!historyInfo) {
    const msg = document.createElement("p");
    msg.className = "detail-placeholder";
    msg.textContent = "No history recorded for this test yet.";
    container.appendChild(msg);
  } else {
    const list = document.createElement("ul");
    list.className = "history-list";
    
    const addedAt = new Date(historyInfo.added_at);
    const addedItem = document.createElement("li");
    addedItem.innerHTML = `<span class="history-label">Added:</span> <span class="history-date history-date--added">${addedAt.toLocaleString()}</span>`;
    list.appendChild(addedItem);
    
    const passedAt = historyInfo.last_passed_at;
    const passedItem = document.createElement("li");
    if (passedAt.startsWith("1970")) {
        passedItem.innerHTML = `<span class="history-label">Passed:</span> <span class="history-date history-date--never">Never passed</span>`;
    } else {
        const date = new Date(passedAt);
        passedItem.innerHTML = `<span class="history-label">Passed:</span> <span class="history-date history-date--passed">${date.toLocaleString()}</span>`;
    }
    list.appendChild(passedItem);
    
    container.appendChild(list);
  }
  
  testHistoryDetail.appendChild(container);
}

async function loadExamples() {
  if (!exampleListEl) return;
  try {
    const response = await fetch("/api/examples");
    if (!response.ok) {
      throw new Error(`HTTP ${response.status}`);
    }
    const data = await response.json();
  examples = data.examples ?? [];
  const collectionExamples = examplesForCurrentCollection();
  if (!selectedExampleId && collectionExamples.length) {
    selectedExampleId = collectionExamples[0].id;
    selectedExampleFile = collectionExamples[0].files[0]?.path ?? null;
    if (selectedExampleFile) {
      loadExampleSource(selectedExampleFile);
    }
    resetExampleArtifacts();
  }
  renderExampleList();
  renderExampleDetail();
  updateExampleButtons();
  } catch (error) {
    recordError("Examples", getErrorMessage(error));
    if (exampleListEl) {
      exampleListEl.innerHTML = `<p class="test-list-empty">Unable to load examples.</p>`;
    }
  }
}

// The set of category labels claimed by a non-default collection.
const SPECIAL_EXAMPLE_CATEGORIES = new Set(
  Object.values(COLLECTION_CATEGORIES).reduce((acc, arr) => acc.concat(arr), [])
);

function exampleBelongsToCollection(example, collection) {
  // Featured is a flag, not a category. Deliberately checked BEFORE the
  // category map and deliberately absent from COLLECTION_CATEGORIES: adding it
  // there would make SPECIAL_EXAMPLE_CATEGORIES swallow the featured examples'
  // real categories and empty out the other tabs.
  if (collection === "featured") return example.featured === true;
  // Stress cases live in their own tab and nowhere else.
  if (collection === "stress") return example.origin === "stress";
  if (example.origin === "stress") return false;
  // Hardware checks too, so they never show up as examples.
  if (collection === "checks") return example.origin === "checks";
  if (example.origin === "checks") return false;
  const cats = COLLECTION_CATEGORIES[collection];
  if (cats) return cats.includes(example.category);
  // Default "examples" collection: everything NOT owned by another collection.
  return !SPECIAL_EXAMPLE_CATEGORIES.has(example.category);
}

function examplesForCurrentCollection() {
  return examples.filter((ex) => exampleBelongsToCollection(ex, currentExampleCollection));
}

// Apply a collection (nav tab): update the hero text, re-select a visible
// example if the current one is filtered out, then re-render.
function applyExampleCollection(collection) {
  currentExampleCollection = EXAMPLE_COLLECTIONS[collection] ? collection : "examples";
  const meta = EXAMPLE_COLLECTIONS[currentExampleCollection];
  const titleEl = document.getElementById("examples-hero-title");
  const subtitleEl = document.getElementById("examples-hero-subtitle");
  if (titleEl) titleEl.textContent = meta.title;
  if (subtitleEl) subtitleEl.textContent = meta.subtitle;

  const visible = examplesForCurrentCollection();
  if (currentExampleCollection === "stress") renderStressScoreboard(visible);
  if (currentExampleCollection === "perf") startPerfLive();
  else stopPerfLive();
  // Spell out what "Run all" will actually start. The label cannot say it
  // without growing to a sentence, and the scope being invisible is what made
  // the button surprising in the first place.
  // Looked up here rather than using the module-level const, which is declared
  // further down the file and would be in the temporal dead zone if this ever
  // ran during initial evaluation.
  const runAllBtn = document.getElementById("run-all-examples-btn");
  if (runAllBtn) {
    runAllBtn.title =
      `Run the ${visible.length} example${visible.length === 1 ? "" : "s"} listed under ${meta.title}`;
  }
  const selectionVisible = visible.some((ex) => ex.id === selectedExampleId);
  if (!selectionVisible) {
    // Leaving an example's page no longer stops it — that is the whole point
    // of the running-apps dock. The run keeps going and stays reachable there.
    const first = visible[0] ?? null;
    selectedExampleId = first ? first.id : null;
    selectedExampleFile = first ? defaultExampleFile(first) : null;
    resetExampleArtifacts();
    if (selectedExampleFile) loadExampleSource(selectedExampleFile);
  }
  renderExampleList();
  renderExampleDetail();
  adoptSelectedExampleRun();
  updateExampleButtons();
}

function renderExampleList() {
  if (!exampleListEl) return;
  exampleListEl.innerHTML = "";
  const visibleExamples = examplesForCurrentCollection();
  if (!visibleExamples.length) {
    exampleListEl.innerHTML = `<p class="test-list-empty">No examples in this collection yet.</p>`;
    return;
  }

  // Fallback if server hasn't provided categories yet
  const activeCategories = exampleCategories.length ? exampleCategories : [
    { label: "01-05 Basics", min: 1, max: 5 },
    { label: "06-09 Data Structures", min: 6, max: 9 },
    { label: "10-12 Memory & Safety", min: 10, max: 12 },
    { label: "13-19 Project Structure", min: 13, max: 19 },
    { label: "20-29 Advanced & System", min: 20, max: 29 },
    { label: "90-99 Graphics & Games", min: 90, max: 99 }
  ];

  const groups = new Map();

  visibleExamples.forEach(ex => {
    let category = ex.category;
    // Stress: two shelves, the wins first. The label carries the count.
    if (currentExampleCollection === "stress") {
      category = ex.stress?.verdict === "footgun" ? STRESS_GROUP_FOOTGUN : STRESS_GROUP_HANDLES;
    }
    if (currentExampleCollection === "checks") {
      category = ex.id.startsWith("web") ? "Web runtime" : "GPU layer";
    }
    
    if (!category) {
      const num = parseInt(ex.id.split('_')[0]);
      if (!isNaN(num)) {
        const cat = activeCategories.find(c => num >= c.min && num <= c.max);
        category = cat ? cat.label : "Other";
      } else {
        category = "Other";
      }
    }

    if (!groups.has(category)) groups.set(category, []);
    groups.get(category).push(ex);
  });

  const fragment = document.createDocumentFragment();
  
  // Sort categories: use order of activeCategories if possible
  const categoryOrder = activeCategories.map(c => c.label);
  const sortedCategoryNames = Array.from(groups.keys()).sort((a, b) => {
    const idxA = categoryOrder.indexOf(a);
    const idxB = categoryOrder.indexOf(b);
    if (idxA !== -1 && idxB !== -1) return idxA - idxB;
    if (idxA !== -1) return -1;
    if (idxB !== -1) return 1;
    if (a === "Other") return 1;
    if (b === "Other") return -1;
    return a.localeCompare(b);
  });

  sortedCategoryNames.forEach(catName => {
    const catExamples = groups.get(catName);
    if (!catExamples.length) return;

    const header = document.createElement("h5");
    header.className = "example-category-title";
    header.textContent = catName;
    fragment.appendChild(header);

    catExamples.forEach((example) => {
      const button = document.createElement("button");
      button.type = "button";
      button.className = `example-card${selectedExampleId === example.id ? " is-active" : ""}`;
      if (example.hidden) button.classList.add("is-hidden-example");
      
      const displayName = formatExampleName(example.name);
      const targetSummary = describeExampleTargets(example);
      const hiddenBadge = example.hidden ? ' <span class="badge pending" style="font-size: 0.6rem; vertical-align: middle;">HIDDEN</span>' : '';
      // Only OUTSIDE the Featured tab. In it, every card would carry the badge,
      // which tells the reader nothing they cannot see from the tab they are on.
      const featuredBadge =
        example.featured && currentExampleCollection !== "featured"
          ? ' <span class="badge badge--featured">Featured</span>'
          : '';
      const num = exampleNumber(example);
      const numBadge = num ? `<span class="example-num">${num}</span>` : '';
      const stressBadge = example.stress ? stressVerdictBadge(example.stress.verdict) : '';
      // The list thumbnail is the example's primary screenshot, if it has one.
      const thumb = example.thumbnail
        ? `<img class="example-thumb" src="${example.thumbnail}" alt="" loading="lazy" />`
        : '';

      button.innerHTML = `${thumb}<div class="example-card__text"><h4>${numBadge}${displayName}${hiddenBadge}${featuredBadge}${stressBadge}</h4><p>${example.stress ? escapeHtml(example.description ?? "") : targetSummary}</p></div>`;
      
      button.addEventListener("click", () => {
        // Selecting another example leaves any running app alone; the dock
        // keeps it visible and the panel re-adopts whatever this one is doing.
        const previousId = selectedExampleId;
        selectedExampleId = example.id;
        if (previousId !== selectedExampleId) resetExampleArtifacts();
        selectedExampleFile = defaultExampleFile(example);
        renderExampleList();
        renderExampleDetail();
        if (selectedExampleFile) loadExampleSource(selectedExampleFile);
        adoptSelectedExampleRun();
      });
      fragment.appendChild(button);
    });
  });

  exampleListEl.appendChild(fragment);
}

function startExamplesBackgroundAnimation() {
  const canvas = document.getElementById("examples-bg-canvas");
  if (!canvas) return;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;

  if (examplesBgFrame) cancelAnimationFrame(examplesBgFrame);

  const triangles = [];
  const count = 15;

  for (let i = 0; i < count; i++) {
    triangles.push({
      x: Math.random() * window.innerWidth,
      y: Math.random() * window.innerHeight,
      size: 50 + Math.random() * 150,
      rotation: Math.random() * Math.PI * 2,
      rotationSpeed: (Math.random() - 0.5) * 0.01,
      speedX: (Math.random() - 0.5) * 0.5,
      speedY: (Math.random() - 0.5) * 0.5,
      hue: Math.random() * 360
    });
  }

  function animate() {
    if (canvas.width !== window.innerWidth || canvas.height !== window.innerHeight) {
      canvas.width = window.innerWidth;
      canvas.height = window.innerHeight;
    }

    ctx.clearRect(0, 0, canvas.width, canvas.height);

    triangles.forEach(t => {
      t.x += t.speedX;
      t.y += t.speedY;
      t.rotation += t.rotationSpeed;

      if (t.x < -t.size) t.x = canvas.width + t.size;
      if (t.x > canvas.width + t.size) t.x = -t.size;
      if (t.y < -t.size) t.y = canvas.height + t.size;
      if (t.y > canvas.height + t.size) t.y = -t.size;

      ctx.save();
      ctx.translate(t.x, t.y);
      ctx.rotate(t.rotation);
      ctx.beginPath();
      ctx.moveTo(0, -t.size / 2);
      ctx.lineTo(t.size / 2, t.size / 2);
      ctx.lineTo(-t.size / 2, t.size / 2);
      ctx.closePath();
      
      const gradient = ctx.createLinearGradient(-t.size/2, -t.size/2, t.size/2, t.size/2);
      gradient.addColorStop(0, `hsla(${t.hue}, 70%, 80%, 0.2)`);
      gradient.addColorStop(1, `hsla(${(t.hue + 60) % 360}, 70%, 80%, 0.05)`);
      
      ctx.fillStyle = gradient;
      ctx.fill();
      ctx.strokeStyle = `hsla(${t.hue}, 70%, 80%, 0.3)`;
      ctx.lineWidth = 1;
      ctx.stroke();
      ctx.restore();
    });

    examplesBgFrame = requestAnimationFrame(animate);
  }

  animate();
}

function stopExamplesBackgroundAnimation() {
  if (examplesBgFrame) {
    cancelAnimationFrame(examplesBgFrame);
    examplesBgFrame = null;
  }
}

function renderExampleDetail() {
  if (!exampleTitle || !exampleEntryLabel || !exampleFilesList) return;
  const example = getSelectedExample();
  if (!example) {
    exampleTitle.textContent = "Select an example";
    exampleEntryLabel.textContent = "";
    if (exampleScreenshotsEl) {
      exampleScreenshotsEl.hidden = true;
      exampleScreenshotsEl.innerHTML = "";
    }
    renderStressPanel(null);
    exampleRunActive = false;
    exampleWatchActive = false;
    if (exampleCustomActions) {
      exampleCustomActions.innerHTML = "";
      exampleCustomActions.hidden = true;
    }
    updateExampleButtons();
    exampleFilesList.innerHTML = `<p class="test-list-empty">Select an example to view files.</p>`;
    exampleSourceTitle.textContent = "Select a file";
    exampleSourceCode.innerHTML = "<code>No file selected.</code>";
    clearExampleOutput();
    setExampleStatus("Idle");
    resetExampleArtifacts();
    resetExampleDownloads(undefined, true);
    return;
  }

  const detailNum = exampleNumber(example);
  exampleTitle.textContent = (detailNum ? `${detailNum} · ` : "") + formatExampleName(example.name);
  const details = [`Entry: ${example.entry}`];
  const targetSummary = describeExampleTargets(example);
  if (targetSummary) {
    details.push(`Targets: ${targetSummary}`);
  }
  if (example.description) {
    details.push(example.description);
  }
  exampleEntryLabel.textContent = details.join(" · ");
  renderExampleBuildStat();
  renderExampleScreenshots(example);
  renderStressPanel(example);
  updateExampleButtons();
  renderExampleFiles(example);
  loadExampleDownloads(example.id);

  if (!selectedExampleFile && example.files.length) {
    selectedExampleFile = example.files[0].path;
    loadExampleSource(selectedExampleFile);
  } else if (selectedExampleFile) {
    exampleSourceTitle.textContent = selectedExampleFile;
  } else {
    exampleSourceTitle.textContent = "Select a file";
    exampleSourceCode.innerHTML = "<code>No file selected.</code>";
  }
  if (exampleEditMode && selectedExampleFile) {
    loadExampleSource(selectedExampleFile);
  } else {
    updateExampleEditorView();
  }
}

function renderExampleScreenshots(example) {
  if (!exampleScreenshotsEl) return;
  const shots = example.screenshots ?? (example.thumbnail ? [example.thumbnail] : []);
  if (!shots.length) {
    exampleScreenshotsEl.hidden = true;
    exampleScreenshotsEl.innerHTML = "";
    return;
  }
  exampleScreenshotsEl.hidden = false;
  exampleScreenshotsEl.innerHTML = shots
    .map((src) => `<a class="example-shot" href="${src}" target="_blank" rel="noopener"><img src="${src}" alt="${formatExampleName(example.name)} screenshot" loading="lazy" /></a>`)
    .join("");
}

function renderExampleFiles(example) {
  if (!exampleFilesList) return;
  exampleFilesList.innerHTML = "";
  if (!example.files.length) {
    exampleFilesList.innerHTML = `<p class="test-list-empty">No files in this example yet.</p>`;
    return;
  }

  // Group by directory prefix so the listing reads as a shallow tree.
  // Server already sorts text > image > font, then by path within each
  // kind, so directory clusters fall in a sensible order without us
  // re-sorting here. Files at the example root are grouped under "".
  const groups = new Map();
  for (const file of example.files) {
    const slash = file.path.lastIndexOf("/");
    const dir = slash >= 0 ? file.path.slice(0, slash) : "";
    if (!groups.has(dir)) groups.set(dir, []);
    groups.get(dir).push(file);
  }

  const fragment = document.createDocumentFragment();
  for (const [dir, files] of groups) {
    if (dir.length > 0) {
      const header = document.createElement("div");
      header.className = "example-file-dir";
      header.textContent = dir + "/";
      fragment.appendChild(header);
    }
    for (const file of files) {
      const button = document.createElement("button");
      button.type = "button";
      const indented = dir.length > 0 ? " is-indented" : "";
      const kind = file.kind || "text";
      button.className = `example-file-btn example-file-kind-${kind}${indented}${
        selectedExampleFile === file.path ? " is-active" : ""
      }`;
      const icon = exampleFileIcon(kind);
      const sizeHint =
        kind !== "text" && typeof file.size === "number"
          ? ` <span class="example-file-size">${formatBytes(file.size)}</span>`
          : "";
      button.innerHTML = `<span class="example-file-icon">${icon}</span><span class="example-file-name">${escapeHtml(
        file.name
      )}</span>${sizeHint}`;
      button.addEventListener("click", () => {
        selectedExampleFile = file.path;
        renderExampleFiles(example);
        loadExampleSource(file.path);
      });
      fragment.appendChild(button);
    }
  }
  exampleFilesList.appendChild(fragment);
}

function exampleFileIcon(kind) {
  if (kind === "image") return "🖼";
  if (kind === "font") return "𝐀";
  if (kind === "binary") return "📦";
  return "📄";
}

// Run controls: Run + Watch, driven by the global Target/Profile
// dropdowns (no per-target button matrix, no Build). The Restart button
// lives in the top status bar next to Stop (see updateRestartExampleButton);
// it force-stops any current Run/Watch process, then starts a normal Run.
function updateRestartExampleButton(example, target, targetId, supported) {
  if (!restartExampleBtn) return;
  const usable = Boolean(example) && supported && Boolean(target && target.supportsExampleRun);
  restartExampleBtn.disabled = !usable;
  if (!example) {
    restartExampleBtn.title = "Select an example to restart";
  } else if (supported) {
    restartExampleBtn.title = `Restart with ${target?.label ?? targetId}`;
  } else {
    restartExampleBtn.title = `${formatExampleName(example.name)} doesn't support the ${targetId} target`;
  }
}

function renderExampleTargetButtons(example) {
  if (!exampleTargetActions) return;
  exampleTargetActions.innerHTML = "";
  if (!example) {
    exampleTargetActions.hidden = true;
    updateRestartExampleButton(null, null, "", false);
    return;
  }
  exampleTargetActions.hidden = false;

  const targetId = getGlobalTarget();
  const target = getTargetById(targetId);
  const supportedList = Array.isArray(example.supportedTargets) ? example.supportedTargets : [];
  const supported = supportedList.length === 0 || supportedList.includes(targetId);
  updateRestartExampleButton(example, target, targetId, supported);

  const row = document.createElement("div");
  row.className = "example-actions-row";

  const runBtn = document.createElement("button");
  runBtn.type = "button";
  runBtn.textContent = "Run";
  runBtn.disabled = exampleRunActive || !supported || !(target && target.supportsExampleRun);
  runBtn.title = supported
    ? `Run with ${target?.label ?? targetId}`
    : `${formatExampleName(example.name)} doesn't support the ${targetId} target`;
  runBtn.addEventListener("click", () => triggerExampleRun("run"));
  row.appendChild(runBtn);

  const canWatch = supported && target && target.supportsExampleWatch;
  const watchBtn = document.createElement("button");
  watchBtn.type = "button";
  watchBtn.classList.add("secondary");
  watchBtn.textContent = "Watch";
  watchBtn.disabled = exampleRunActive || !canWatch;
  watchBtn.title = canWatch ? `Watch with ${target?.label ?? targetId}` : `Watch is not available for the ${targetId} target`;
  watchBtn.addEventListener("click", () => triggerExampleRun("watch"));
  row.appendChild(watchBtn);

  if (!supported) {
    const note = document.createElement("span");
    note.className = "example-target-note";
    note.textContent = `Unavailable for ${target?.label ?? targetId}`;
    row.appendChild(note);
  }

  exampleTargetActions.appendChild(row);
}

function renderExampleActions(example) {
  if (!exampleCustomActions) return;
  exampleCustomActions.innerHTML = "";
  if (!example || !Array.isArray(example.actions) || !example.actions.length) {
    exampleCustomActions.hidden = true;
    return;
  }
  exampleCustomActions.hidden = false;
  const selection = getExampleDownloadSelection(example.id);
  const fragment = document.createDocumentFragment();
  example.actions.forEach((action) => {
    const button = document.createElement("button");
    button.type = "button";
    button.className = "secondary";
    button.textContent = action.label;
    if (isSelectedDownloadAction(action.id, selection)) {
      button.classList.add("is-selected");
    }
    const hints = [];
    if (action.description) {
      hints.push(action.description);
    }
    const requiresTarget = action.targetId;
    const resolvedTargetId = resolveExampleTargetId(example, requiresTarget);
    if (!resolvedTargetId) {
      button.disabled = true;
      hints.push("No targets available");
    }
    if (requiresTarget) {
      const hasTarget = Boolean(getTargetById(requiresTarget));
      if (!hasTarget) {
        button.disabled = true;
        hints.push(`Requires target: ${requiresTarget}`);
      }
      if (example.supportedTargets?.length && !example.supportedTargets.includes(requiresTarget)) {
        button.disabled = true;
        hints.push(`Unavailable for target: ${requiresTarget}`);
      }
    }
    if (exampleRunActive) {
      button.disabled = true;
    }
    if (hints.length) {
      button.title = hints.join("\n");
    }
    button.dataset.actionId = action.id;
    button.addEventListener("click", () => triggerExampleRun("action", resolvedTargetId, action.id));
    fragment.appendChild(button);
  });
  exampleCustomActions.innerHTML = "";
  exampleCustomActions.appendChild(fragment);
}

function getSelectedExample() {
  return examples.find((ex) => ex.id === selectedExampleId) ?? null;
}

function getTargetById(targetId) {
  if (!targetId) return null;
  return availableTargets.find((target) => target.id === targetId) ?? null;
}

// Targets offered for an example that does not declare its own in a .raepack.
//
// COMPILED ONLY. This used to be live + every compiled variant, which put four
// buttons under most examples: Live is deprecated (the bytecode VM is frozen),
// and compiled-debug / compiled-profiler are build profiles rather than ways to
// run an example -- a row of them reads as four things worth trying when there
// is one. An example that genuinely runs somewhere else says so in its pack,
// which is how the WASM examples get their button.
function getDefaultCompilerTargetIds() {
  const curated = availableTargets
    .map((target) => target.id)
    .filter((id) => id === "compiled");
  if (curated.length) return curated;
  return availableTargets.map((target) => target.id);
}

// --- In-browser WASM viewer -------------------------------------------------
// Run a built .wasm via a minimal WASI shim (same one used everywhere) and
// return the bytes it wrote to stdout. Display examples reshape those bytes
// into a framebuffer on the viewer canvas; others echo as text.
class WasiExit { constructor(code) { this.code = code; } }

function runWasmCaptureStdout(bytes) {
  const stdout = [];
  let mem;
  const dv = () => new DataView(mem.buffer);
  const u8 = () => new Uint8Array(mem.buffer);
  const wasi = {
    proc_exit(c) { throw new WasiExit(c); },
    fd_write(fd, iovs, n, nw) {
      const v = dv(), b = u8(); let w = 0;
      for (let i = 0; i < n; i++) {
        const p = iovs + i * 8, buf = v.getUint32(p, true), len = v.getUint32(p + 4, true);
        if (fd === 1) for (let j = 0; j < len; j++) stdout.push(b[buf + j]);
        w += len;
      }
      v.setUint32(nw, w, true); return 0;
    },
    args_sizes_get(c, b) { dv().setUint32(c, 0, true); dv().setUint32(b, 0, true); return 0; },
    args_get() { return 0; },
    environ_sizes_get(c, b) { dv().setUint32(c, 0, true); dv().setUint32(b, 0, true); return 0; },
    environ_get() { return 0; },
    fd_prestat_get() { return 8; }, fd_prestat_dir_name() { return 8; },
    fd_fdstat_get() { return 0; }, fd_close() { return 0; },
    fd_seek() { return 0; }, fd_read() { return 0; }, clock_time_get() { return 0; },
    random_get(p, l) { const b = u8(); for (let i = 0; i < l; i++) b[p + i] = (Math.random() * 256) | 0; return 0; }
  };
  return WebAssembly.instantiate(bytes, { wasi_snapshot_preview1: wasi }).then(({ instance }) => {
    mem = instance.exports.memory;
    try { instance.exports._start(); } catch (e) { if (!(e instanceof WasiExit)) throw e; }
    return stdout;
  });
}

function showExampleViewer(example) {
  const viewer = document.getElementById("example-viewer");
  const canvas = document.getElementById("canvas");
  const statusEl = document.getElementById("example-viewer-status");
  if (!viewer || !canvas) return;
  const d = example && example.display;
  // Only show the canvas viewer for display examples when WASM is the target.
  const active = Boolean(d) && getGlobalTarget() === "wasm";
  viewer.hidden = !active;
  if (active) {
    canvas.hidden = false;
    // Assigning canvas.width/height ALWAYS clears the bitmap (even to the same
    // value), so only do it when the size actually changes — otherwise the
    // re-render triggered after a draw (updateExampleButtons) would wipe the
    // freshly-rendered frame.
    if (canvas.width !== d.width) canvas.width = d.width;
    if (canvas.height !== d.height) canvas.height = d.height;
    canvas.style.aspectRatio = `${d.width} / ${d.height}`;
    // Shape the window to the example's aspect (16:9 default, 9:16 for portrait
    // examples like a mobile UI) instead of a fixed-height letterboxed box.
    const stage = canvas.closest(".example-viewer__stage");
    if (stage) {
      stage.hidden = false;
      stage.style.setProperty("--arw", d.width);
      stage.style.setProperty("--arh", d.height);
    }
  }
}

function resetExampleViewerCanvas() {
  const canvas = document.getElementById("canvas");
  if (!canvas) return null;
  const replacement = canvas.cloneNode(false);
  canvas.replaceWith(replacement);
  return replacement;
}

async function runWasmWebApp(example) {
  const statusEl = document.getElementById("example-viewer-status");
  if (!example.display) return;
  const canvas = resetExampleViewerCanvas();
  if (!canvas) return;
  showExampleViewer(example);
  exampleRunActive = true;
  setExampleStatus("Building browser WASM…", "is-running", "WASM");
  if (statusEl) statusEl.textContent = "building SDL3 + WebGPU browser bundle…";
  updateExampleButtons();
  try {
    let embeddedWebGpu = false;
    try {
      embeddedWebGpu = Boolean(await navigator.gpu?.requestAdapter());
    } catch {
      embeddedWebGpu = false;
    }
    const entry = resolveExampleEntry(example, "wasm");
    const res = await fetch("/api/examples/web-app", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        entry,
        profile: getGlobalProfile(),
        presentation: embeddedWebGpu ? "embedded" : "external",
        width: example.display.width,
        height: example.display.height
      })
    });
    const result = await res.json();
    if (!embeddedWebGpu) {
      if (!res.ok || !result.pageUrl) throw new Error(result.error || `HTTP ${res.status}`);
      const openRes = await fetch("/api/examples/web-app/open", { method: "POST" });
      const openResult = await openRes.json();
      if (!openRes.ok) throw new Error(openResult.error || `HTTP ${openRes.status}`);
      const stage = canvas.closest(".example-viewer__stage");
      if (stage) stage.hidden = true;
      if (statusEl) statusEl.textContent = "embedded WebGPU unavailable; running in managed Chrome window";
      setExampleStatus("Running · Chrome", "is-success", "WASM");
      appendExampleOutput(
        "Embedded browser has no WebGPU adapter; launched the WASM app in a managed Chrome window.",
        "stdout"
      );
      return;
    }
    if (!res.ok || !result.moduleUrl) throw new Error(result.error || `HTTP ${res.status}`);
    const imported = await import(`${result.moduleUrl}?run=${Date.now()}`);
    const createRaeApp = imported.default;
    if (typeof createRaeApp !== "function") throw new Error("Browser module has no default factory export");
    activeWasmWebAppModule = await createRaeApp({
      canvas,
      locateFile: (file) => new URL(file, new URL(result.moduleUrl, window.location.href)).href,
      print: (line) => appendExampleOutput(String(line), "stdout"),
      printErr: (line) => appendExampleOutput(String(line), "stderr")
    });
    canvas.tabIndex = 0;
    canvas.focus();
    if (statusEl) statusEl.textContent = "running SDL3 + WebGPU in embedded render area";
    setExampleStatus("Running · Embedded", "is-success", "WASM");
    appendExampleOutput("Browser WASM bundle built; running in the embedded WebGPU canvas.", "stdout");
  } catch (error) {
    const message = getErrorMessage(error);
    if (statusEl) statusEl.textContent = `build failed: ${message}`;
    appendExampleOutput(message, "stderr");
    setExampleStatus("WASM build failed", "is-failure", "WASM");
    activeWasmWebAppModule = null;
    exampleRunActive = false;
    updateExampleButtons();
  }
}

async function runWasmInBrowser(example) {
  const canvas = resetExampleViewerCanvas();
  const statusEl = document.getElementById("example-viewer-status");
  const d = example.display;
  if (!canvas || !d) return;
  showExampleViewer(example);
  exampleRunActive = true;
  setExampleStatus("Building WASM…", "is-running", "WASM");
  if (statusEl) statusEl.textContent = "building…";
  updateExampleButtons();
  try {
    const entry = resolveExampleEntry(example, "wasm");
    const res = await fetch(`/api/examples/wasm?entry=${encodeURIComponent(entry)}`);
    if (!res.ok) {
      const msg = await res.text();
      if (statusEl) statusEl.textContent = "build failed";
      appendExampleOutput(msg, "stderr");
      setExampleStatus("WASM build failed", "is-failure", "WASM");
      return;
    }
    if (statusEl) statusEl.textContent = "rendering…";
    const t0 = performance.now();
    const out = await runWasmCaptureStdout(await res.arrayBuffer());
    const ms = (performance.now() - t0).toFixed(0);
    const expected = d.width * d.height * 3;
    if (out.length === expected) {
      const ctx = canvas.getContext("2d");
      const img = ctx.createImageData(d.width, d.height);
      for (let i = 0, p = 0; i < d.width * d.height; i++) {
        img.data[i * 4] = out[p++]; img.data[i * 4 + 1] = out[p++];
        img.data[i * 4 + 2] = out[p++]; img.data[i * 4 + 3] = 255;
      }
      ctx.putImageData(img, 0, 0);
      if (statusEl) statusEl.textContent = `rendered ${d.width}×${d.height} in WASM · ${ms} ms`;
      setExampleStatus("Rendered", "is-success", "WASM");
    } else {
      if (statusEl) statusEl.textContent = `unexpected output (${out.length} bytes)`;
      appendExampleOutput(`WASM produced ${out.length} bytes (expected ${expected}).`, "stderr");
      setExampleStatus("Unexpected output", "is-failure", "WASM");
    }
  } catch (e) {
    if (statusEl) statusEl.textContent = "error: " + e.message;
    appendExampleOutput("WASM run error: " + e.message, "stderr");
    setExampleStatus("WASM run error", "is-failure", "WASM");
  } finally {
    exampleRunActive = false;
    updateExampleButtons();
  }
}

// Hack-free threading: build a *threaded* wasm (Rae `spawn` -> wasi.thread-spawn)
// and run it via a runner Web Worker that owns one shared memory and spawns a
// child worker per Rae thread. `_start` blocks on pthread_join (atomic.wait),
// which is only legal off the page's main thread — so the whole run lives in the
// runner worker; the page just draws the framebuffer it posts back. Needs
// cross-origin isolation (COOP/COEP, set by the server). Used for wasmRealThreads.
async function runWasmSpawn(example) {
  const canvas = resetExampleViewerCanvas();
  const statusEl = document.getElementById("example-viewer-status");
  const d = example.display;
  if (!canvas || !d) return;
  showExampleViewer(example);
  exampleRunActive = true;
  setExampleStatus("Building WASM…", "is-running", "WASM");
  if (statusEl) statusEl.textContent = "building threaded wasm…";
  updateExampleButtons();
  try {
    if (!self.crossOriginIsolated) {
      throw new Error("page is not cross-origin isolated (COOP/COEP) — shared memory unavailable; reload the dashboard");
    }
    const entry = resolveExampleEntry(example, "wasm");
    const res = await fetch(`/api/examples/wasm?entry=${encodeURIComponent(entry)}&threads=1`);
    if (!res.ok) {
      const msg = await res.text();
      if (statusEl) statusEl.textContent = "build failed";
      appendExampleOutput(msg, "stderr");
      setExampleStatus("WASM build failed", "is-failure", "WASM");
      return;
    }
    const bytes = await res.arrayBuffer();
    const module = await WebAssembly.compile(bytes);
    const W = d.width, H = d.height;
    if (statusEl) statusEl.textContent = "rendering (Rae spawn → wasm threads)…";
    const t0 = performance.now();
    const workerUrl = new URL("/wasm-spawn-worker.js", self.location.href).href;
    const result = await new Promise((resolve, reject) => {
      const runner = new Worker(workerUrl);
      runner.onmessage = (ev) => {
        if (ev.data.type === "done") { runner.terminate(); resolve(ev.data); }
        else if (ev.data.type === "error") { runner.terminate(); reject(new Error(ev.data.error)); }
      };
      runner.onerror = (err) => { runner.terminate(); reject(new Error(err.message || "runner error")); };
      const pool = Math.max(2, Math.min(Number(navigator.hardwareConcurrency) || 4, 8));
      runner.postMessage({ type: "run", module, bytes, workerUrl, w: W, h: H, pool });
    });
    const ms = (performance.now() - t0).toFixed(0);
    const out = new Uint8Array(result.buf);
    const expected = W * H * 3;
    if (out.length === expected) {
      const ctx = canvas.getContext("2d");
      const img = ctx.createImageData(W, H);
      for (let i = 0, p = 0; i < W * H; i++) {
        img.data[i * 4] = out[p++]; img.data[i * 4 + 1] = out[p++];
        img.data[i * 4 + 2] = out[p++]; img.data[i * 4 + 3] = 255;
      }
      ctx.putImageData(img, 0, 0);
      if (statusEl) statusEl.textContent = `rendered ${W}×${H} · Rae spawn on ${result.threads} wasm threads · ${ms} ms`;
      setExampleStatus(`Rendered · ${result.threads} Rae threads`, "is-success", "WASM");
    } else {
      if (statusEl) statusEl.textContent = `unexpected output (${out.length} bytes)`;
      appendExampleOutput(`WASM produced ${out.length} bytes (expected ${expected}).`, "stderr");
      setExampleStatus("Unexpected output", "is-failure", "WASM");
    }
  } catch (e) {
    if (statusEl) statusEl.textContent = "error: " + e.message;
    appendExampleOutput("WASM spawn run error: " + e.message, "stderr");
    setExampleStatus("WASM run error", "is-failure", "WASM");
  } finally {
    exampleRunActive = false;
    updateExampleButtons();
  }
}

// WebGPU compute raytracer: the scene is authored in Rae (run the wasm to get
// the packed f32 scene buffer), the per-pixel path tracing runs as a WGSL
// compute shader on the GPU (raytrace.wgsl). Used for examples flagged webgpu.
async function runWebGPU(example) {
  const canvas = resetExampleViewerCanvas();
  const statusEl = document.getElementById("example-viewer-status");
  const d = example.display;
  if (!canvas || !d) return;
  showExampleViewer(example);
  exampleRunActive = true;
  setExampleStatus("Starting WebGPU…", "is-running", "WebGPU");
  if (statusEl) statusEl.textContent = "checking WebGPU…";
  updateExampleButtons();
  try {
    if (!navigator.gpu) throw new Error("WebGPU not available in this browser (navigator.gpu missing)");
    const adapter = await navigator.gpu.requestAdapter();
    if (!adapter) throw new Error("no WebGPU adapter (GPU unavailable)");
    const device = await adapter.requestDevice();

    // 1) Author the scene in Rae: build the wasm + run it to get the f32 buffer.
    if (statusEl) statusEl.textContent = "building scene (Rae)…";
    const entry = resolveExampleEntry(example, "wasm");
    const wres = await fetch(`/api/examples/wasm?entry=${encodeURIComponent(entry)}`);
    if (!wres.ok) throw new Error("scene build failed: " + (await wres.text()).slice(0, 200));
    const stdout = await runWasmCaptureStdout(await wres.arrayBuffer());
    const sceneBytes = Uint8Array.from(stdout);
    const sceneF32 = new Float32Array(sceneBytes.buffer, 0, sceneBytes.length >> 2);
    const sphereCount = (sceneF32.length - 19) / 10;

    // 2) Fetch the WGSL kernel.
    const sres = await fetch(`/api/examples/source?path=${encodeURIComponent(example.id + "/raytrace.wgsl")}`);
    if (!sres.ok) throw new Error("could not load raytrace.wgsl");
    const wgsl = (await sres.json()).contents;

    if (statusEl) statusEl.textContent = "compiling shader + dispatching…";
    const W = d.width, H = d.height, SAMPLES = 32, MAX_DEPTH = 12;
    const t0 = performance.now();

    const module = device.createShaderModule({ code: wgsl });
    const info = await module.getCompilationInfo();
    const errors = info.messages.filter((m) => m.type === "error");
    if (errors.length) throw new Error("WGSL: " + errors.map((m) => `${m.lineNum}:${m.linePos} ${m.message}`).join("; "));

    const pipeline = device.createComputePipeline({ layout: "auto", compute: { module, entryPoint: "main" } });

    const params = new Uint32Array([W, H, SAMPLES, MAX_DEPTH, sphereCount, 0, 0, 0]);
    const paramsBuf = device.createBuffer({ size: params.byteLength, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    device.queue.writeBuffer(paramsBuf, 0, params);

    const sceneBuf = device.createBuffer({ size: Math.max(16, sceneF32.byteLength), usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST });
    device.queue.writeBuffer(sceneBuf, 0, sceneF32);

    const outBytes = W * H * 4;
    const outBuf = device.createBuffer({ size: outBytes, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC });
    const readBuf = device.createBuffer({ size: outBytes, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });

    const bindGroup = device.createBindGroup({
      layout: pipeline.getBindGroupLayout(0),
      entries: [
        { binding: 0, resource: { buffer: paramsBuf } },
        { binding: 1, resource: { buffer: sceneBuf } },
        { binding: 2, resource: { buffer: outBuf } }
      ]
    });

    const enc = device.createCommandEncoder();
    const pass = enc.beginComputePass();
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, bindGroup);
    pass.dispatchWorkgroups(Math.ceil(W / 8), Math.ceil(H / 8));
    pass.end();
    enc.copyBufferToBuffer(outBuf, 0, readBuf, 0, outBytes);
    device.queue.submit([enc.finish()]);

    await readBuf.mapAsync(GPUMapMode.READ);
    const pixels = new Uint8ClampedArray(readBuf.getMappedRange().slice(0));
    readBuf.unmap();
    const ms = (performance.now() - t0).toFixed(0);

    const ctx = canvas.getContext("2d");
    const img = new ImageData(pixels, W, H); // packed RGBA8 already in [R,G,B,A] order
    ctx.putImageData(img, 0, 0);
    if (statusEl) statusEl.textContent = `rendered ${W}×${H} · WGSL compute on GPU · ${SAMPLES} spp · ${ms} ms`;
    setExampleStatus("Rendered · GPU", "is-success", "WebGPU");
  } catch (e) {
    if (statusEl) statusEl.textContent = "error: " + e.message;
    appendExampleOutput("WebGPU run error: " + e.message, "stderr");
    setExampleStatus("WebGPU error", "is-failure", "WebGPU");
  } finally {
    exampleRunActive = false;
    updateExampleButtons();
  }
}

function getExampleTargetIds(example) {
  if (!example) return [];
  const supported = Array.isArray(example.supportedTargets) ? example.supportedTargets : null;
  const available = new Set(availableTargets.map((target) => target.id));
  if (supported && supported.length) {
    const filtered = supported.filter((id) => available.has(id));
    if (!filtered.length) {
      return [];
    }
    if (example.defaultTargetId && available.has(example.defaultTargetId)) {
      if (!filtered.includes(example.defaultTargetId)) {
        return [example.defaultTargetId, ...filtered];
      }
    }
    return filtered;
  }
  let base = getDefaultCompilerTargetIds();
  if (example.defaultTargetId && available.has(example.defaultTargetId)) {
    if (!base.includes(example.defaultTargetId)) {
      base = [example.defaultTargetId, ...base];
    }
  }
  return base;
}

function getExampleTargets(example) {
  return getExampleTargetIds(example)
    .map((id) => getTargetById(id))
    .filter(Boolean);
}

function resolveExampleTargetId(example, preferredTargetId) {
  const candidates = getExampleTargetIds(example);
  if (preferredTargetId && candidates.includes(preferredTargetId)) {
    return preferredTargetId;
  }
  if (example?.defaultTargetId && candidates.includes(example.defaultTargetId)) {
    return example.defaultTargetId;
  }
  return candidates[0] ?? null;
}

function resolveExampleEntry(example, targetId) {
  if (!example) return "";
  if (example.targetEntries && targetId && example.targetEntries[targetId]) {
    return example.targetEntries[targetId];
  }
  return example.entry;
}

function setExampleStatus(label, modifierClass, targetLabel) {
  if (!exampleStatusChip) return;
  exampleStatusChip.textContent = targetLabel ? `${label} · ${targetLabel}` : label;
  exampleStatusChip.classList.remove("is-running", "is-success", "is-failure");
  if (modifierClass) {
    exampleStatusChip.classList.add(...modifierClass.split(" "));
  }
}

function clearExampleOutput() {
  if (!exampleOutput) return;
  exampleOutput.innerHTML = `<div class="terminal-line">Run an example to see output.</div>`;
  exampleLineClassifier.reset();
  clearBuildProgressBar();
}

function appendExampleOutput(text, stream = "stdout") {
  if (!exampleOutput) return;
  allExampleLogLines.push({ text, stream });
  const lineEl = document.createElement("div");
  lineEl.className = `terminal-line ${exampleLineClassifier.classify(text, stream)}`;
  lineEl.textContent = text;
  exampleOutput.appendChild(lineEl);
  exampleOutput.scrollTop = exampleOutput.scrollHeight;
}

function handleExampleArtifacts(event) {
  if (!isExampleEventRelevant(event.exampleId, event.entry)) {
    return;
  }
  currentExampleArtifacts = Array.isArray(event.files) ? event.files : [];
  currentExampleArtifactsTarget = event.targetLabel ?? "";
  renderExampleArtifacts();
}

function renderExampleArtifacts() {
  if (!exampleArtifactsList) return;
  if (!currentExampleArtifacts.length) {
    exampleArtifactsList.innerHTML =
      '<li class="example-artifacts-empty">No files produced for this build.</li>';
  } else {
    exampleArtifactsList.innerHTML = "";
    const fragment = document.createDocumentFragment();
    currentExampleArtifacts.forEach((file) => {
      const item = document.createElement("li");
      item.className = "example-artifacts-item";
      const name = document.createElement("span");
      name.textContent = file.path;
      const meta = document.createElement("span");
      meta.textContent = `${file.size} B · ${file.hash}`;
      item.appendChild(name);
      item.appendChild(meta);
      fragment.appendChild(item);
    });
    exampleArtifactsList.appendChild(fragment);
  }
  if (exampleArtifactsHint) {
    exampleArtifactsHint.textContent = currentExampleArtifactsTarget
      ? `Generated for ${currentExampleArtifactsTarget}.`
      : "Hybrid or compiled builds will list their files here.";
  }
}

function resetExampleArtifacts(
  message = "Build an example to inspect bundle contents for each target."
) {
  currentExampleArtifacts = [];
  currentExampleArtifactsTarget = "";
  if (exampleArtifactsList) {
    exampleArtifactsList.innerHTML = `<li class="example-artifacts-empty">${message}</li>`;
  }
  if (exampleArtifactsHint) {
    exampleArtifactsHint.textContent = "Hybrid or compiled builds will list their files here.";
  }
}

function setExampleArtifactsPending(targetLabel) {
  currentExampleArtifacts = [];
  currentExampleArtifactsTarget = targetLabel ?? "";
  if (exampleArtifactsList) {
    exampleArtifactsList.innerHTML = `<li class="example-artifacts-empty">Building ${targetLabel ?? "selected"} bundle…</li>`;
  }
  if (exampleArtifactsHint) {
    exampleArtifactsHint.textContent = "Collecting build outputs…";
  }
}

function parseDownloadActionId(actionId) {
  if (!actionId) return null;
  const match = /^simulate-(dev|release)-v(\d+)$/.exec(actionId);
  if (!match) return null;
  return { profile: match[1], version: `version${match[2]}` };
}

function getExampleDownloadSelection(exampleId) {
  if (!exampleId) return null;
  let selection = downloadSelections.get(exampleId);
  if (!selection) {
    selection = { dev: null, release: null };
    downloadSelections.set(exampleId, selection);
  }
  return selection;
}

function markExampleDownloadSelection(exampleId, actionId) {
  const parsed = parseDownloadActionId(actionId);
  if (!parsed) return;
  const selection = getExampleDownloadSelection(exampleId);
  if (!selection) return;
  selection[parsed.profile] = parsed.version;
}

function isSelectedDownloadAction(actionId, selection) {
  const parsed = parseDownloadActionId(actionId);
  if (!parsed || !selection) return false;
  return selection[parsed.profile] === parsed.version;
}

function resetExampleDownloads(
  message = "Use the hybrid helper buttons to stage VM chunks for download.",
  hide = false
) {
  currentExampleDownloads = [];
  if (exampleDownloadsSection) {
    exampleDownloadsSection.hidden = hide;
  }
  if (exampleDownloadsList) {
    exampleDownloadsList.innerHTML = `<li class="example-downloads-empty">${message}</li>`;
  }
  if (exampleDownloadsHint) {
    exampleDownloadsHint.textContent =
      "Simulated downloads will appear here after running the helper scripts.";
  }
}

function renderExampleDownloads() {
  if (!exampleDownloadsSection || !exampleDownloadsList) return;
  if (!currentExampleDownloads.length) {
    exampleDownloadsSection.hidden = false;
    exampleDownloadsList.innerHTML =
      '<li class="example-downloads-empty">No staged downloads yet.</li>';
    return;
  }
  exampleDownloadsSection.hidden = false;
  const selection = getExampleDownloadSelection(selectedExampleId);
  const fragment = document.createDocumentFragment();
  currentExampleDownloads.forEach((profile) => {
    if (!Array.isArray(profile.builds) || !profile.builds.length) {
      return;
    }
    const isCurrent = selection && selection[profile.profile] === profile.version;
    profile.builds.forEach((build) => {
      const item = document.createElement("li");
      item.className = "example-downloads-item";
      if (isCurrent) {
        item.classList.add("is-current");
      }
      const heading = document.createElement("div");
      heading.className = "example-downloads-build-heading";
      const title = document.createElement("span");
      title.textContent = `${profile.profile} · ${profile.version} · ${build.name}`;
      heading.appendChild(title);
      if (isCurrent) {
        const badge = document.createElement("span");
        badge.className = "example-downloads-badge";
        badge.textContent = "Current";
        heading.appendChild(badge);
      }
      item.appendChild(heading);
      const fileList = document.createElement("div");
      fileList.className = "example-downloads-files";
      build.files.forEach((file) => {
        const row = document.createElement("div");
        row.textContent = `${file.name} — ${formatBytes(file.size)} — ${file.hash.slice(0, 12)}…`;
        fileList.appendChild(row);
      });
      item.appendChild(fileList);
      fragment.appendChild(item);
    });
  });
  exampleDownloadsList.innerHTML = "";
  exampleDownloadsList.appendChild(fragment);
}

async function loadExampleDownloads(exampleId) {
  if (!exampleId) {
    resetExampleDownloads(undefined, true);
    return;
  }
  if (!exampleDownloadsSection || !exampleDownloadsList) {
    return;
  }
  try {
    const response = await fetch(
      `/api/examples/downloads?example=${encodeURIComponent(exampleId)}`
    );
    if (!response.ok) {
      throw new Error(`HTTP ${response.status}`);
    }
    const data = await response.json();
    currentExampleDownloads = Array.isArray(data.downloads) ? data.downloads : [];
    renderExampleDownloads();
  } catch (error) {
    recordError("Example downloads", getErrorMessage(error));
    resetExampleDownloads("Failed to load staged downloads.", false);
  }
}

function updateExampleButtons() {
  const example = getSelectedExample();
  renderExampleTargetButtons(example);
  if (stopExampleBtn) {
    stopExampleBtn.disabled = !exampleRunActive;
  }
  renderExampleActions(example);
  showExampleViewer(example);
}

function updateExampleEditorView() {
  if (!exampleEditor || !exampleSourceCode) return;
  if (exampleEditMode) {
    exampleEditor.hidden = false;
    exampleSourceCode.style.display = "none";
    exampleEditor.value = "";
  } else {
    exampleEditor.hidden = true;
    exampleSourceCode.style.display = "";
  }
}

function toggleExampleEdit() {
  exampleEditMode = !exampleEditMode;
  exampleEditorDirty = false;
  if (toggleEditExampleBtn) {
    toggleEditExampleBtn.textContent = exampleEditMode ? "Cancel edit" : "Edit";
  }
  if (saveExampleBtn) {
    saveExampleBtn.disabled = true;
  }
  updateExampleEditorView();
  if (exampleEditMode && selectedExampleFile) {
    loadExampleSource(selectedExampleFile);
  }
}

async function saveExampleSource() {
  if (!exampleEditMode || !selectedExampleFile || !exampleEditor) {
    return;
  }
  const contents = exampleEditor.value;
  try {
    const response = await fetch("/api/examples/save", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ path: selectedExampleFile, contents })
    });
    if (!response.ok) {
      throw new Error(`HTTP ${response.status}`);
    }
    exampleEditorDirty = false;
    if (saveExampleBtn) {
      saveExampleBtn.disabled = true;
    }
    loadExampleSource(selectedExampleFile);
  } catch (error) {
    recordError("Example save", getErrorMessage(error));
  }
}

const runAllExamplesBtn = document.getElementById("run-all-examples-btn");
const exampleTargetSelect = document.getElementById("example-target-select");
const exampleProfileSelect = document.getElementById("example-profile-select");

// Global, persisted run settings (target + profile), shared by every example's
// Run/Watch and the Run-all batch. Remembered across examples and sessions.
const RUN_TARGET_KEY = "rae_example_target";
const RUN_PROFILE_KEY = "rae_example_profile";
function getGlobalTarget() { return exampleTargetSelect?.value || "live"; }
function getGlobalProfile() { return exampleProfileSelect?.value || "release"; }
// Profile (Release/Debug) only changes the Compiled target's gcc -O level;
// Live and WASM have no debug/release variants, so gray it out for them.
function syncProfileEnabled() {
  if (!exampleProfileSelect) return;
  const t = getGlobalTarget();
  const usesProfile = t === "compiled" || t.startsWith("compiled-");
  exampleProfileSelect.disabled = !usesProfile;
  exampleProfileSelect.closest(".run-select")?.classList.toggle("is-disabled", !usesProfile);
  exampleProfileSelect.title = usesProfile
    ? "Build profile for the Compiled target"
    : "Profile only applies to the Compiled target";
}
if (exampleTargetSelect) {
  const saved = localStorage.getItem(RUN_TARGET_KEY);
  if (saved) exampleTargetSelect.value = saved;
  exampleTargetSelect.addEventListener("change", () => {
    localStorage.setItem(RUN_TARGET_KEY, exampleTargetSelect.value);
    syncProfileEnabled();
    // Re-render so Run/Watch availability reflects the new target.
    updateExampleButtons();
  });
}
if (exampleProfileSelect) {
  const saved = localStorage.getItem(RUN_PROFILE_KEY);
  if (saved) exampleProfileSelect.value = saved;
  exampleProfileSelect.addEventListener("change", () => {
    localStorage.setItem(RUN_PROFILE_KEY, exampleProfileSelect.value);
  });
}
syncProfileEnabled();

// Replace the native <select> for Target/Profile with a themed custom dropdown
// so the OPEN menu is styled too. The <select> stays in the DOM (hidden) as the
// source of truth — value reads and change/disabled handling above are unchanged.
function enhanceSelect(select) {
  if (!select || select.dataset.enhanced) return;
  select.dataset.enhanced = "1";
  const wrap = document.createElement("div");
  wrap.className = "run-dd";
  select.parentNode.insertBefore(wrap, select);
  wrap.appendChild(select);

  const trigger = document.createElement("button");
  trigger.type = "button";
  trigger.className = "run-dd__trigger";
  const menu = document.createElement("div");
  menu.className = "run-dd__menu";
  menu.hidden = true;
  wrap.appendChild(trigger);
  wrap.appendChild(menu);

  const close = () => { menu.hidden = true; wrap.classList.remove("is-open"); };
  const render = () => {
    trigger.textContent = select.options[select.selectedIndex]?.text ?? "";
    trigger.disabled = select.disabled;
    menu.innerHTML = "";
    Array.from(select.options).forEach((opt) => {
      const item = document.createElement("button");
      item.type = "button";
      item.className = "run-dd__option" + (opt.selected ? " is-active" : "");
      item.textContent = opt.text;
      item.addEventListener("click", () => {
        if (select.value !== opt.value) {
          select.value = opt.value;
          select.dispatchEvent(new Event("change", { bubbles: true }));
        }
        render();
        close();
      });
      menu.appendChild(item);
    });
  };
  trigger.addEventListener("click", (e) => {
    e.stopPropagation();
    if (trigger.disabled) return;
    if (menu.hidden) { render(); menu.hidden = false; wrap.classList.add("is-open"); }
    else { close(); }
  });
  document.addEventListener("click", (e) => { if (!wrap.contains(e.target)) close(); });
  document.addEventListener("keydown", (e) => { if (e.key === "Escape") close(); });
  // Reflect external changes (syncProfileEnabled toggles select.disabled; other
  // code may set select.value) onto the trigger.
  new MutationObserver(render).observe(select, { attributes: true, attributeFilter: ["disabled"] });
  render();
}
enhanceSelect(exampleTargetSelect);
enhanceSelect(exampleProfileSelect);

runAllExamplesBtn?.addEventListener("click", () => runAllExamples());

// Run-all budgets. Build: generous, the C compiler on the big examples takes
// tens of seconds at -O2 on a loaded machine. Run: what the app gets AFTER
// @@RAE_APP_START@@ — long enough for a window to open, lay out and draw a
// few frames, short enough that sixty examples finish in the same sitting.
const RUN_ALL_BUILD_BUDGET_MS = 120000;
const RUN_ALL_RUN_BUDGET_MS = 10000;

async function runAllExamples() {
  if (exampleRunActive) {
    pushStatusItem("An example is already running. Please stop it first.");
    return;
  }

  const targetId = getGlobalTarget();
  
  isBatchRunning = true;
  batchResults = [];
  exampleBuildTimings.clear();
  exampleAppStartedAt.clear();
  exampleRunExitCodes.clear();
  exampleRunLines.clear();
  hideBatchReport();
  
  // THIS TAB'S examples, not every example there is. The same list the sidebar
  // is showing, so "Run all" runs exactly what you can see -- pressing it in
  // "2D renderer" used to start all sixty-odd examples across every category.
  const batchExamples = examplesForCurrentCollection();
  const collectionTitle = EXAMPLE_COLLECTIONS[currentExampleCollection]?.title ?? "Examples";

  pushStatusItem(
    `Starting batch run of ${batchExamples.length} ${collectionTitle} example${batchExamples.length === 1 ? "" : "s"} (${targetId} mode)…`
  );

  for (const example of batchExamples) {
    if (!example.id) continue;
    
    // Skip examples that require manual staging or complex setup
    if (example.id.includes("hybrid_hot_reload")) {
      batchResults.push({
        id: example.id,
        name: example.name,
        success: false,
        skipped: true,
        errors: ["Requires manual version staging"]
      });
      continue;
    }

    // Skip examples not supporting the current mode
    if (Array.isArray(example.supportedTargets) && example.supportedTargets.length > 0) {
      if (!example.supportedTargets.includes(targetId)) {
        batchResults.push({
          id: example.id,
          name: example.name,
          success: false,
          skipped: true,
          errors: [`Mode "${targetId}" not supported by this example.`]
        });
        continue;
      }
    }
    
    // Select the example first
    selectedExampleId = example.id;
    selectedExampleFile = example.files[0]?.path ?? null;
    renderExampleList();
    renderExampleDetail();
    
    if (selectedExampleFile) {
      await loadExampleSource(selectedExampleFile);
    }
    
    // Small delay to allow UI to breathe/update
    await new Promise(resolve => setTimeout(resolve, 50));
    
    const entry = resolveExampleEntry(example, targetId);
    if (!entry) {
      batchResults.push({
        id: example.id,
        name: example.name,
        success: false,
        skipped: true,
        errors: [`Target ${targetId} not supported`]
      });
      continue;
    }
    
    appendExampleOutput(`\n--- AUTOMATED RUN: ${example.name} (${targetId}) ---`, "stdout");

    const beforeRunIdx = allExampleLogLines.length;
    // The id of THIS run, from the run response itself. It used to be read
    // from activeExampleRunId, which the socket event sets a moment later, so
    // the batch often captured null, never matched the app-start marker, sat
    // out the whole 120 s build budget and then blamed the build.
    const runId = (await triggerExampleRun("run", targetId)) ?? activeExampleRunId;
    if (!runId) {
      batchResults.push({
        id: example.id,
        name: example.name,
        success: false,
        skipped: false,
        errors: ["the run could not be started"]
      });
      continue;
    }

    // Two budgets, not one. The compiler prints @@RAE_APP_START@@ (server:
    // example-app-started) the moment the built binary is exec'd, so the
    // build gets its own allowance and the app ALWAYS gets its full run
    // window afterwards — a slow C compile used to eat the whole 10 s and
    // Tetris never even opened. If no start marker arrives (a target that
    // does not emit one), the run window starts at launch, as before.
    const start = Date.now();
    let appStart = null;
    let buildTimedOut = false;
    while (exampleRunActive) {
      appStart = exampleAppStartedAt.get(runId) ?? null;
      if (appStart !== null) break;
      if (Date.now() - start >= RUN_ALL_BUILD_BUDGET_MS) { buildTimedOut = true; break; }
      await new Promise(resolve => setTimeout(resolve, 100));
    }
    if (exampleRunActive && !buildTimedOut) {
      const runFrom = appStart ?? start;
      while (exampleRunActive && (Date.now() - runFrom < RUN_ALL_RUN_BUDGET_MS)) {
        await new Promise(resolve => setTimeout(resolve, 100));
      }
    }

    const timedOut = exampleRunActive;
    if (timedOut) {
      const which = buildTimedOut
        ? `BUILD TIME LIMIT REACHED (${RUN_ALL_BUILD_BUDGET_MS / 1000}s) for ${example.name}`
        : `RUN TIME LIMIT REACHED (${RUN_ALL_RUN_BUDGET_MS / 1000}s after start) for ${example.name}`;
      appendExampleOutput(`\n--- ${which} ---`, "stdout");
      await stopExampleRun();
    }
    const timing = exampleBuildTimings.get(runId) ?? null;

    // Look only at this example's lines, and only count real errors —
    // warnings (gcc/clang) and raylib's INFO/WARNING console output are
    // not failures. Interactive examples that ran the full 10s window
    // without crashing pass too.
    // The run's own lines, by run id — allExampleLogLines is replaced when
    // the run starts, so a slice from beforeRunIdx saw nothing past the
    // first example and no batch ever reported an error line.
    const runLines = exampleRunLines.get(runId) ?? allExampleLogLines.slice(beforeRunIdx);
    const errorLines = runLines.filter(l => isRealError(l.text, l.stream)).map(l => l.text);
    let success = errorLines.length === 0;
    // A stress case is judged by its verdict, not by error lines: a footgun
    // that prints a compile error on purpose is a pass, a FIXED? is not.
    let stressVerdict = null;
    if (example.stress) {
      stressVerdict = computeStressVerdict(
        example.stress,
        exampleRunExitCodes.get(runId) ?? null,
        runLines,
        appStart !== null
      );
      success = stressVerdict.kind !== "fixed" && stressVerdict.kind !== "fail";
      errorLines.length = 0;
      if (!success) errorLines.push(stressVerdict.line);
    }

    // A build that never finished is a failure even with no error line: the
    // app was never exercised.
    const buildFailed = buildTimedOut && timedOut;
    batchResults.push({
      id: example.id,
      name: example.name,
      success: success && !buildFailed,
      skipped: false,
      errors: buildFailed ? [`build did not finish within ${RUN_ALL_BUILD_BUDGET_MS / 1000}s`, ...errorLines] : (success ? [] : errorLines),
      buildMs: timing?.totalMs ?? null,
      msPerKloc: timing?.msPerKloc ?? null,
      lines: timing?.lines ?? null,
      ranMs: appStart !== null ? Math.max(0, Date.now() - appStart) : null,
      stressVerdict
    });
    
    // Short pause between examples
    await new Promise(resolve => setTimeout(resolve, 500));
  }
  
  isBatchRunning = false;
  pushStatusItem(`Completed batch run of ${collectionTitle} examples.`);
  if (currentExampleCollection === "stress") {
    recordStressRun(batchResults);
    renderStressScoreboard(examplesForCurrentCollection());
  }
  renderBatchReport();
}

function hideBatchReport() {
  const report = document.getElementById("batch-report");
  if (report) report.hidden = true;
}

function renderBatchReport() {
  const report = document.getElementById("batch-report");
  const summary = document.getElementById("batch-report-summary");
  const content = document.getElementById("batch-report-content");
  if (!report || !summary || !content) return;
  
  const total = batchResults.length;
  const successes = batchResults.filter(r => r.success).length;
  const skipped = batchResults.filter(r => r.skipped).length;
  const failures = total - successes - skipped;
  const mode = getGlobalTarget();
  
  summary.textContent = `[${mode}] ${successes} passed, ${failures} failed, ${skipped} skipped (${total} total).`;
  // Green unless something actually FAILED. Skips are not failures -- an
  // example that cannot run on the selected target has not gone wrong.
  report.classList.toggle("batch-report--clean", failures === 0);
  // Nothing to copy on a clean run, so do not offer to.
  const copyBtn = document.getElementById("copy-batch-errors-btn");
  if (copyBtn) copyBtn.hidden = failures === 0;
  
  content.innerHTML = "";
  // Build cost per example, from the compiler's timing line. Every ran example
  // gets a row, so the table doubles as the "which builds are slow" view.
  const timed = batchResults.filter(r => !r.skipped && r.buildMs !== null && r.buildMs !== undefined);
  if (timed.length > 0) {
    const table = document.createElement("table");
    table.className = "batch-timing-table";
    const fmt = (ms) => `${(ms / 1000).toFixed(1)}s`;
    table.innerHTML = `<thead><tr><th>Example</th><th>Build</th><th>s / kloc</th><th>Lines</th><th>Ran</th></tr></thead>`;
    const tbody = document.createElement("tbody");
    for (const r of timed) {
      const tr = document.createElement("tr");
      tr.className = r.success ? "" : "is-failed";
      tr.innerHTML = `<td>${r.name}</td><td>${fmt(r.buildMs)}</td><td>${r.msPerKloc ? (r.msPerKloc / 1000).toFixed(2) : "–"}</td><td>${r.lines ? Number(r.lines).toLocaleString() : "–"}</td><td>${r.ranMs !== null && r.ranMs !== undefined ? fmt(r.ranMs) : "–"}</td>`;
      tbody.appendChild(tr);
    }
    table.appendChild(tbody);
    content.appendChild(table);
  }
  // Stress: one verdict line per case, the shelves' colors, before the
  // problem list (a FIXED? is listed there too, as the call to action it is).
  const verdicts = batchResults.filter(r => r.stressVerdict);
  if (verdicts.length > 0) {
    const list = document.createElement("div");
    list.className = "stress-verdicts";
    for (const r of verdicts) {
      const row = document.createElement("div");
      row.className = `stress-verdict stress-verdict--${r.stressVerdict.kind}`;
      row.textContent = r.stressVerdict.line;
      list.appendChild(row);
    }
    content.appendChild(list);
  }
  const problemResults = batchResults.filter(r => !r.success);
  
  if (problemResults.length === 0) {
    const p = document.createElement("p");
    p.className = "batch-report-summary";
    p.textContent = "All examples ran successfully without errors.";
    content.appendChild(p);
  } else if (failures === 0) {
    // Skips only. Say so before listing them, or a green panel full of entries
    // looks like it is reporting problems.
    const p = document.createElement("p");
    p.className = "batch-report-summary";
    p.textContent = `No failures. ${skipped} example${skipped === 1 ? "" : "s"} skipped:`;
    content.appendChild(p);
    problemResults.forEach(res => {
      const div = document.createElement("div");
      div.className = "batch-error-entry batch-error-entry--skipped";
      const logContent = res.errors.length > 0 ? res.errors.join("\n") : "No details available.";
      div.innerHTML = `<h4>${res.name} (skipped)</h4><div class="batch-error-log">${logContent}</div>`;
      content.appendChild(div);
    });
  } else {
    problemResults.forEach(res => {
      const div = document.createElement("div");
      div.className = "batch-error-entry";
      if (res.skipped) {
        div.classList.add("batch-error-entry--skipped");
      }
      const title = res.skipped ? `${res.name} (skipped)` : res.name;
      const logContent = res.errors.length > 0 ? res.errors.join("\n") : "No error details available.";
      div.innerHTML = `<h4>${title}</h4><div class="batch-error-log">${logContent}</div>`;
      content.appendChild(div);
    });
  }
  
  report.hidden = false;
  // Scroll to report after a small delay
  setTimeout(() => {
    report.scrollIntoView({ behavior: "smooth", block: "start" });
  }, 100);
}

const copyBatchErrorsBtn = document.getElementById("copy-batch-errors-btn");
const closeBatchReportBtn = document.getElementById("close-batch-report-btn");

copyBatchErrorsBtn?.addEventListener("click", () => {
  const mode = getGlobalTarget();
  
  // Only include ACTUAL failures (not successes, and NOT skipped)
  const actualFailures = batchResults.filter(r => !r.success && !r.skipped);
  
  const reportText = actualFailures
    .map(r => `--- ${r.name} ---\n${r.errors.join("\n")}`)
    .join("\n\n");
    
  const summaryText = `Batch Run Summary [${mode}]: ${batchResults.filter(r => r.success).length} passed, ${actualFailures.length} failed, ${batchResults.filter(r => r.skipped).length} skipped.\n\n`;
  
  writeToClipboard(summaryText + reportText).then(() => {
    flashCopyState(copyBatchErrorsBtn, "Copied all errors!");
    setTimeout(() => flashCopyState(copyBatchErrorsBtn, null, false), 2000);
  });
});

closeBatchReportBtn?.addEventListener("click", () => hideBatchReport());

async function triggerExampleRun(mode = "run", targetId = null, actionId = null) {
  const example = getSelectedExample();
  if (!example) return;
  // RESTART PRESERVES WATCH. Restart used to resolve to "run"
  // unconditionally, so restarting a watched app silently dropped it to a
  // one-shot run: the app came back, the file watching did not, and the
  // next save simply did nothing. Captured before stopExampleRun() below,
  // which clears the flag.
  const wasWatching = mode === "restart" && exampleWatchActive;
  const effectiveMode = mode === "restart" ? (wasWatching ? "watch" : "run") : mode;
  // Honor the chosen target directly (global dropdown, or explicit from
  // run-all/actions). No silent fallback — the supportedTargets guard below
  // blocks genuinely-unsupported combos (e.g. a raylib example on WASM).
  const resolvedTargetId = targetId ?? getGlobalTarget();
  const target = resolvedTargetId ? getTargetById(resolvedTargetId) : null;
  if (!target) {
    setExampleStatus("No targets configured", "is-failure");
    return;
  }
  if (Array.isArray(example.supportedTargets) && example.supportedTargets.length) {
    if (!example.supportedTargets.includes(target.id)) {
      setExampleStatus("Example unavailable for target", "is-failure", target.label);
      return;
    }
  }
  // Display examples on the WASM target render in-browser to the canvas viewer
  // rather than running headless on the server (which would only emit bytes).
  if (effectiveMode === "run" && resolvedTargetId === "wasm" && example.display && !isBatchRunning) {
    if (mode === "restart" && exampleRunActive) {
      await stopExampleRun();
    }
    if (example.wasmWebApp) await runWasmWebApp(example);
    else if (example.webgpu) await runWebGPU(example);
    else if (example.wasmRealThreads) await runWasmSpawn(example);
    else await runWasmInBrowser(example);
    return;
  }
  if (effectiveMode === "run" && !target.supportsExampleRun) {
    setExampleStatus("Target missing run command", "is-failure", target.label);
    return;
  }
  if (effectiveMode === "watch" && !target.supportsExampleWatch) {
    setExampleStatus("Target cannot watch examples", "is-failure", target.label);
    return;
  }
  if (effectiveMode === "build" && !target.supportsExampleBuild) {
    setExampleStatus("Target missing build command", "is-failure", target.label);
    return;
  }
  if (mode === "restart" && exampleRunActive) {
    setExampleStatus("Restarting…", "is-running", target.label);
    await stopExampleRun();
  }
  exampleRunActive = true;
  exampleWatchActive = effectiveMode === "watch";
  pendingExampleRunId = example.id;
  const label =
    mode === "restart"
      ? (wasWatching ? "Restarting watch…" : "Restarting…")
      : effectiveMode === "watch"
      ? "Starting watch…"
      : effectiveMode === "build"
        ? "Building…"
        : effectiveMode === "action"
          ? "Running action…"
          : "Starting…";
  setExampleStatus(label, "is-running", target.label);
  updateExampleButtons();
  if (effectiveMode === "build") {
    setExampleArtifactsPending(target.label);
  }
  try {
    const entry = resolveExampleEntry(example, target.id);
    if (!entry) {
      throw new Error("Example entry path missing for selected target.");
    }
    const response = await fetch("/api/examples/run", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        exampleId: example.id,
        entry,
        mode: effectiveMode,
        targetId: target.id,
        profile: getGlobalProfile(),
        watch: effectiveMode === "watch",
        actionId: actionId ?? undefined
      })
    });
    if (!response.ok) {
      throw new Error(`HTTP ${response.status}`);
    }
    // The run id comes back in the response so a caller has it the moment
    // the run exists. The `example-run-started` socket event carries the same
    // id but races the response, and `activeExampleRunId` is only set by that
    // event — reading it right after this call used to yield null.
    const body = await response.json().catch(() => null);
    const runId = typeof body?.runId === "string" ? body.runId : null;
    if (runId && !activeExampleRunId) activeExampleRunId = runId;
    return runId;
  } catch (error) {
    recordError("Example run", getErrorMessage(error));
    setExampleStatus("error", "is-failure", target.label);
    pendingExampleRunId = null;
    exampleRunActive = false;
    exampleWatchActive = false;
    updateExampleButtons();
  }
  return null;
}

// Stop the SELECTED example's run only. With concurrent runs, an unqualified
// stop would take down every other app (including watch sessions the user is
// mid-edit on); pass the run id so the server kills just this one.
async function stopExampleRun() {
  if (activeWasmWebAppModule?._rae_browser_request_stop) {
    activeWasmWebAppModule._rae_browser_request_stop();
    await new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)));
  }
  activeWasmWebAppModule = null;
  const runId = activeExampleRunId ?? findRunForExample(getSelectedExample())?.runId ?? null;
  try {
    await Promise.all([
      fetch("/api/examples/stop", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(runId ? { runId } : {})
      }),
      fetch("/api/examples/web-app", { method: "DELETE" })
    ]);
  } catch (error) {
    recordError("Example run", getErrorMessage(error));
  } finally {
    if (runId) activeExampleRuns.delete(runId);
    activeExampleRunId = null;
    exampleRunActive = false;
    exampleWatchActive = false;
    setExampleStatus("Idle", "", null);
    updateExampleButtons();
    renderRunningDock();
  }
}

async function loadExampleSource(path) {
  if (!exampleSourceCode || !path) return;
  exampleSourceTitle.textContent = path;
  exampleSourceCode.innerHTML = "<code>Loading source…</code>";

  // Branch on the file kind reported by the server. Text files keep
  // the existing highlight-and-show flow; image / font / binary files
  // render a non-editable viewer (no `/api/examples/source` round
  // trip because the bytes aren't UTF-8).
  const example = getSelectedExample();
  const descriptor = example?.files?.find((f) => f.path === path);
  const kind = descriptor?.kind || "text";

  if (kind === "image") {
    const url = `/api/examples/asset?path=${encodeURIComponent(path)}`;
    const sizeHint =
      typeof descriptor?.size === "number" ? ` · ${formatBytes(descriptor.size)}` : "";
    exampleSourceCode.innerHTML = `<div class="example-asset-viewer"><img alt="${escapeHtml(
      path
    )}" src="${url}" /><p class="example-asset-meta">${escapeHtml(path)}${sizeHint}</p></div>`;
    // Image files have no editor mode — keep the editor visually
    // out of the way if it's currently showing.
    if (exampleEditor) exampleEditor.value = "";
    return;
  }

  if (kind === "font" || kind === "binary") {
    const url = `/api/examples/asset?path=${encodeURIComponent(path)}`;
    const sizeHint =
      typeof descriptor?.size === "number" ? formatBytes(descriptor.size) : "?";
    exampleSourceCode.innerHTML = `<div class="example-asset-viewer"><p class="example-asset-binary">${escapeHtml(
      kind === "font" ? "Font asset" : "Binary asset"
    )} · ${sizeHint}</p><p class="example-asset-meta">${escapeHtml(
      path
    )}</p><p class="example-asset-actions"><a href="${url}" download="${escapeHtml(
      descriptor?.name || path
    )}">Download</a></p></div>`;
    if (exampleEditor) exampleEditor.value = "";
    return;
  }

  try {
    const response = await fetch(`/api/examples/source?path=${encodeURIComponent(path)}`);
    if (!response.ok) {
      throw new Error(`HTTP ${response.status}`);
    }
    const data = await response.json();
    const contents = data.contents ?? "";
    const lower = path.toLowerCase();
    const isRae = lower.endsWith(".rae");
    const isPack = lower.endsWith(".raepack");
    const isScene = lower.endsWith(".raescene");
    let highlighted;
    if (isScene) {
      highlighted = highlightRaescene(contents);
    } else if (isRae || isPack) {
      highlighted = highlightRae(contents, isPack);
    } else {
      highlighted = escapeHtml(contents);
    }
    exampleSourceCode.innerHTML = `<code>${highlighted}</code>`;
    if (exampleEditMode && exampleEditor) {
      exampleEditor.value = contents;
      exampleEditorDirty = false;
      if (saveExampleBtn) {
        saveExampleBtn.disabled = true;
      }
    }
  } catch (error) {
    recordError("Example source", getErrorMessage(error));
    exampleSourceCode.innerHTML = "<code>Failed to load file.</code>";
  }
}

function isExampleEventRelevant(exampleId, entry) {
  const example = getSelectedExample();
  if (!example || !entry) {
    return false;
  }
  if (exampleId && example.id !== exampleId) {
    return false;
  }
  if (example.entry === entry) {
    return true;
  }
  if (example.targetEntries) {
    return Object.values(example.targetEntries).includes(entry);
  }
  return false;
}

function formatBytes(bytes) {
  if (!Number.isFinite(bytes)) return `${bytes}`;
  const units = ["B", "KB", "MB", "GB"];
  let value = bytes;
  let unitIndex = 0;
  while (value >= 1024 && unitIndex < units.length - 1) {
    value /= 1024;
    unitIndex += 1;
  }
  return `${value.toFixed(value >= 10 || unitIndex === 0 ? 0 : 1)} ${units[unitIndex]}`;
}

function groupTestCases(entries) {
  const map = new Map();
  for (const testCase of entries) {
    const { key, label } = deriveGroupKey(testCase.name);
    if (!map.has(key)) {
      map.set(key, { label, tests: [] });
    }
    map.get(key).tests.push(testCase);
  }

  return Array.from(map.entries())
    .sort(([a], [b]) => a.localeCompare(b))
    .map(([, value]) => {
      value.tests.sort((a, b) => a.name.localeCompare(b.name));
      return value;
    });
}

function deriveGroupKey(name) {
  if (name.includes("/")) {
    const segment = name.split("/")[0];
    return { key: segment, label: segment };
  }
  const [prefix, ...rest] = name.split("_");
  if (!rest.length) {
    return { key: prefix ?? "misc", label: prefix ?? "Misc" };
  }
  return { key: prefix ?? "group", label: `${prefix ?? "Group"}_*` };
}

function recomputeSummaryCounts() {
  const counts = { passed: 0, failed: 0 };
  for (const testCase of testCases.values()) {
    if (testCase.status === "pass") counts.passed += 1;
    else counts.failed += 1;
  }
  summaryCounts = counts;
}

async function refreshStatisticsPanels() {
  if (statsTestsList && !testDurationMetrics.length) setStatsListPlaceholder(statsTestsList, "Loading test metrics…");
  if (statsBuildsList && !buildDurationMetrics.length) setStatsListPlaceholder(statsBuildsList, "Loading build metrics…");
  if (lineCountHistory && !compilerLineMetrics.length) setStatsListPlaceholder(lineCountHistory, "Loading snapshots…");
  if (lineCountEmpty && !compilerLineMetrics.length) {
    lineCountEmpty.style.display = "flex";
    lineCountEmpty.textContent = "Loading line counts…";
  }
  try {
    const [testsResult, buildsResult, compilerResult, speedResult] = await Promise.allSettled([
      fetchMetricSeries("tests.duration_ms"),
      fetchMetricSeries("builds.duration_ms"),
      fetchCompilerLineMetrics(),
      fetchMetricSeries("compiler.lines_per_s")
    ]);
    if (speedResult.status === "fulfilled") {
      compilerSpeedMetrics = speedResult.value;
      renderMetricList(statsSpeedList, compilerSpeedMetrics, "compiler.lines_per_s", statsSpeedMoreBtn);
    } else {
      compilerSpeedMetrics = [];
      setStatsListPlaceholder(statsSpeedList, "Failed to load compiler speed.");
      recordError("Stats", getErrorMessage(speedResult.reason));
    }
    if (testsResult.status === "fulfilled") {
      testDurationMetrics = testsResult.value;
      renderMetricList(statsTestsList, testDurationMetrics, "tests.duration_ms", statsTestsMoreBtn);
    } else {
      testDurationMetrics = [];
      setStatsListPlaceholder(statsTestsList, "Failed to load test stats.");
      recordError("Stats", getErrorMessage(testsResult.reason));
    }
    if (buildsResult.status === "fulfilled") {
      buildDurationMetrics = buildsResult.value;
      renderMetricList(statsBuildsList, buildDurationMetrics, "builds.duration_ms", statsBuildsMoreBtn);
    } else {
      buildDurationMetrics = [];
      setStatsListPlaceholder(statsBuildsList, "Failed to load build stats.");
      recordError("Stats", getErrorMessage(buildsResult.reason));
    }
    if (compilerResult.status === "fulfilled") {
      compilerLineMetrics = compilerResult.value;
      if (lineCountEmpty) lineCountEmpty.style.display = "none";
      renderLineCountDetails(compilerLineMetrics);
    } else {
      compilerLineMetrics = [];
      if (lineCountEmpty) {
        lineCountEmpty.style.display = "flex";
        lineCountEmpty.textContent = "Failed to load compiler metrics.";
      }
      if (lineCountSummary) lineCountSummary.textContent = "";
      setStatsListPlaceholder(lineCountHistory, "No snapshots available.");
      recordError("Stats", getErrorMessage(compilerResult.reason));
    }
    scheduleLineChartRender();
  } catch (error) {
    recordError("Stats", getErrorMessage(error));
  }
}

async function fetchMetricSeries(metric, limit = 1000) {
  const response = await fetch(
    `/api/stats/recent?metric=${encodeURIComponent(metric)}&limit=${limit}`
  );
  if (!response.ok) {
    throw new Error(`HTTP ${response.status}`);
  }
  const payload = await response.json();
  return Array.isArray(payload.data) ? payload.data : [];
}

async function fetchCompilerLineMetrics(limit = 1000) {
  const response = await fetch(`/api/stats/compiler-metrics?limit=${limit}`);
  if (!response.ok) {
    throw new Error(`HTTP ${response.status}`);
  }
  const payload = await response.json();
  return Array.isArray(payload.data) ? payload.data : [];
}

function renderMetricList(listEl, entries, metricName, moreBtn) {
  if (!listEl) return;
  listEl.innerHTML = "";
  if (!entries.length) {
    setStatsListPlaceholder(listEl, "No stats recorded yet.");
    if (moreBtn) moreBtn.hidden = true;
    return;
  }
  
  const initialLimit = 3;
  const showAll = moreBtn?.dataset.expanded === "true";
  const visibleEntries = showAll ? entries : entries.slice(0, initialLimit);

  if (listEl) {
    listEl.classList.toggle("is-expanded", showAll);
  }

  if (moreBtn) {
    moreBtn.hidden = entries.length <= initialLimit;
    moreBtn.textContent = showAll ? "Show less" : "More...";
    
    // Setup click handler if not already done
    if (!moreBtn.onclick) {
      moreBtn.onclick = () => {
        const isExpanded = moreBtn.dataset.expanded === "true";
        moreBtn.dataset.expanded = String(!isExpanded);
        renderMetricList(listEl, entries, metricName, moreBtn);
      };
    }
  }

  for (const entry of visibleEntries) {
    const item = document.createElement("li");
    item.className = "stats-item";

    const value = document.createElement("div");
    value.textContent = formatMetricValue(metricName, entry.value);

    const meta = document.createElement("div");
    const timestamp = entry.timestamp ? new Date(entry.timestamp).toLocaleString() : "Unknown time";
    const status = metricName === "compiler.lines_per_s"
      ? formatSpeedDetail(entry.metadata)
      : formatMetricStatus(entry.metadata);
    meta.innerHTML = `<strong>${status}</strong><br/><time>${timestamp}</time>`;
    meta.style.textAlign = "right";

    item.appendChild(value);
    item.appendChild(meta);
    listEl.appendChild(item);
  }
}

function setStatsListPlaceholder(listEl, message) {
  if (!listEl) return;
  listEl.innerHTML = "";
  const empty = document.createElement("li");
  empty.className = "stats-empty";
  empty.textContent = message;
  listEl.appendChild(empty);
}

// A duration a person can read at a glance. Test and build runs span four
// orders of magnitude -- a unit test in 40 ms, a full suite in six minutes --
// and raw milliseconds serve neither end: "362130.0 ms" has to be counted on
// fingers before it means anything.
//
// The unit is chosen from the magnitude, and the largest unit always keeps a
// second, smaller one where it exists, because "6 min" alone throws away the
// difference between a suite that got slower and one that did not.
function formatDurationMs(ms) {
  if (!Number.isFinite(ms) || ms < 0) return String(ms);
  if (ms < 1000) return `${Math.round(ms)} ms`;
  // EVERYTHING below is derived from ONE rounded second count. Deriving minutes
  // from the unrounded value and seconds from the remainder disagrees at the
  // boundaries: 59950 ms came out as "0 min 60 s".
  const totalSeconds = Math.round(ms / 1000);
  if (totalSeconds < 60) {
    // Sub-minute keeps a decimal: 1.4 s and 1.9 s are meaningfully different.
    return `${(ms / 1000).toFixed(1)} s`;
  }
  const totalMinutes = Math.floor(totalSeconds / 60);
  const seconds = totalSeconds % 60;
  if (totalMinutes < 60) {
    return seconds ? `${totalMinutes} min ${seconds} s` : `${totalMinutes} min`;
  }
  const hours = Math.floor(totalMinutes / 60);
  const minutes = totalMinutes % 60;
  return minutes ? `${hours} h ${minutes} min` : `${hours} h`;
}

function formatMetricValue(metric, value) {
  if (typeof value === "number" && metric === "compiler.lines_per_s") {
    return `${numberFormatter.format(value)} lines/s`;
  }
  if (typeof value === "number") {
    if (metric?.includes("duration")) {
      return formatDurationMs(value);
    }
    return value.toFixed(2);
  }
  return String(value ?? "");
}

// A compiler-speed row: what was measured, and where a backfilled point came
// from.
function formatSpeedDetail(metadata = {}) {
  const lines = typeof metadata.lines === "number" ? numberFormatter.format(metadata.lines) : "?";
  const seconds = typeof metadata.emitMs === "number" ? (metadata.emitMs / 1000).toFixed(1) : "?";
  const source = metadata.backfilled ? " (from a dashboard build)" : "";
  return `${lines} lines in ${seconds} s${source}`;
}

function formatMetricStatus(metadata = {}) {
  const status =
    metadata && typeof metadata.success === "boolean"
      ? metadata.success
        ? "success"
        : "failed"
      : "Recorded";
  const targetLabel =
    metadata && typeof metadata.targetLabel === "string"
      ? metadata.targetLabel
      : metadata && typeof metadata.targetId === "string"
        ? metadata.targetId
        : "";
  return targetLabel ? `${status} · ${targetLabel}` : status;
}

function renderLineCountDetails(entries) {
  if (lineCountSummary) {
    if (!entries.length) {
      lineCountSummary.textContent = "";
    } else {
      const latest = entries[entries.length - 1];
      const lineLabel = numberFormatter.format(latest.lines ?? 0);
      const fileLabel =
        typeof latest.files === "number" ? `${latest.files} files` : "unknown files";
      const timestamp = latest.timestamp ? new Date(latest.timestamp).toLocaleString() : "Unknown time";
      lineCountSummary.textContent = `Latest snapshot: ${lineLabel} lines across ${fileLabel} (${timestamp})`;
    }
  }
  if (!entries.length && lineCountEmpty) {
    lineCountEmpty.style.display = "flex";
    lineCountEmpty.textContent = "Run the metrics script to record compiler line counts.";
  } else if (lineCountEmpty) {
    lineCountEmpty.style.display = "none";
  }
  renderLineCountHistory(entries);
}

function renderLineCountHistory(entries) {
  if (!lineCountHistory) return;
  lineCountHistory.innerHTML = "";
  if (!entries.length) {
    setStatsListPlaceholder(lineCountHistory, "No snapshots recorded yet.");
    if (lineCountMoreBtn) lineCountMoreBtn.hidden = true;
    return;
  }

  const initialLimit = 3;
  const showAll = lineCountMoreBtn?.dataset.expanded === "true";
  const rows = entries.slice().reverse();
  const visibleRows = showAll ? rows : rows.slice(0, initialLimit);

  if (lineCountHistory) {
    lineCountHistory.classList.toggle("is-expanded", showAll);
  }

  if (lineCountMoreBtn) {
    lineCountMoreBtn.hidden = entries.length <= initialLimit;
    lineCountMoreBtn.textContent = showAll ? "Show less" : "More...";
    
    if (!lineCountMoreBtn.onclick) {
      lineCountMoreBtn.onclick = () => {
        const isExpanded = lineCountMoreBtn.dataset.expanded === "true";
        lineCountMoreBtn.dataset.expanded = String(!isExpanded);
        renderLineCountHistory(entries);
      };
    }
  }

  for (const entry of visibleRows) {
    const item = document.createElement("li");
    item.className = "stats-item";
    const lineValue = document.createElement("div");
    lineValue.textContent = `${numberFormatter.format(entry.lines ?? 0)} lines`;
    const meta = document.createElement("div");
    const filesLabel =
      typeof entry.files === "number" ? `${entry.files} files` : "unknown files";
    const timestamp = entry.timestamp ? new Date(entry.timestamp).toLocaleString() : "Unknown time";
    meta.innerHTML = `<strong>${filesLabel}</strong><br/><time>${timestamp}</time>`;
    meta.style.textAlign = "right";
    item.appendChild(lineValue);
    item.appendChild(meta);
    lineCountHistory.appendChild(item);
  }
}

// Per chart: what the hover shows for one point (`point`) and how an axis
// value reads (`axis`).
const chartValueFormatters = {
  speed: {
    point: (entry) => `${numberFormatter.format(entry.value)} lines per second`,
    axis: (value) => `${numberFormatter.format(Math.round(value))} lines/s`
  },
  tests: {
    point: (entry) => {
      const meta = entry.metadata ?? {};
      const cases = typeof meta.passed === "number"
        ? `, ${numberFormatter.format(meta.passed + (meta.failed ?? 0))} cases`
        : "";
      return `${formatDurationMs(entry.value)}${cases}`;
    },
    axis: (value) => `${(value / 60000).toFixed(1)} min`
  },
  builds: {
    point: (entry) => formatDurationMs(entry.value),
    axis: (value) => `${(value / 1000).toFixed(1)} s`
  },
  lines: {
    point: (entry) => `${numberFormatter.format(entry.lines ?? 0)} lines of compiler`,
    axis: (value) => `${numberFormatter.format(Math.round(value))} lines`
  }
};

// The time range each stats graph shows ("1 week" .. "All time"), chosen
// with the buttons above it and remembered per graph.
const CHART_RANGES = [
  { key: "week", label: "1 week", days: 7 },
  { key: "month", label: "1 month", days: 30 },
  { key: "year", label: "1 year", days: 365 },
  { key: "all", label: "All time", days: null }
];
const CHART_RANGE_DEFAULT = "month";

function chartRangeKey(canvas) {
  const saved = localStorage.getItem(`rae-stats-range-${canvas.id}`);
  return CHART_RANGES.some((range) => range.key === saved) ? saved : CHART_RANGE_DEFAULT;
}

// The range buttons, once per graph, above its chart.
function attachChartRangeButtons(canvas) {
  if (canvas.__rangeButtons) return;
  const container = canvas.parentElement;
  const group = document.createElement("div");
  group.className = "chart-range";
  group.setAttribute("role", "group");
  group.setAttribute("aria-label", "Time range");
  for (const range of CHART_RANGES) {
    const button = document.createElement("button");
    button.type = "button";
    button.className = "chart-range__button";
    button.textContent = range.label;
    button.dataset.range = range.key;
    button.addEventListener("click", () => {
      localStorage.setItem(`rae-stats-range-${canvas.id}`, range.key);
      scheduleLineChartRender();
    });
    group.appendChild(button);
  }
  container.parentElement.insertBefore(group, container);
  canvas.__rangeButtons = group;
}

// Draw `entries` (oldest first) over the graph's chosen range. The axis
// starts where the range starts (one month ago, ...) and the line starts
// there too, at the value it had at that moment: interpolated between the
// last point before the range and the first one inside it. Only when the
// data itself begins later does the axis start at the data.
function drawRangedChart(canvas, entries, valueKey, emptyEl, formatValue) {
  attachChartRangeButtons(canvas);
  const key = chartRangeKey(canvas);
  for (const button of canvas.__rangeButtons.children) {
    const active = button.dataset.range === key;
    button.classList.toggle("is-active", active);
    button.setAttribute("aria-pressed", String(active));
  }
  const range = CHART_RANGES.find((candidate) => candidate.key === key);
  let shown = entries;
  const timeOf = (entry) => Date.parse(entry.timestamp ?? "");
  if (range && range.days !== null && entries.length) {
    const firstTime = timeOf(entries[0]);
    const windowStart = Date.now() - range.days * 24 * 60 * 60 * 1000;
    const start = Number.isFinite(firstTime) ? Math.max(windowStart, firstTime) : windowStart;
    const inside = entries.filter((entry) => timeOf(entry) >= start);
    const before = entries.filter((entry) => timeOf(entry) < start).pop();
    shown = inside;
    if (before) {
      let value = before[valueKey];
      const next = inside[0];
      if (next) {
        const beforeTime = timeOf(before);
        const fraction = (start - beforeTime) / Math.max(timeOf(next) - beforeTime, 1);
        value = before[valueKey] + (next[valueKey] - before[valueKey]) * fraction;
      }
      const edge = { timestamp: new Date(start).toISOString(), [valueKey]: value, interpolated: true };
      shown = [edge, ...inside];
      // No point inside the range: the value held from before it, to now
      if (!next) shown.push({ ...edge, timestamp: new Date().toISOString() });
    }
  }
  drawMetricChart(canvas, shown, valueKey, emptyEl, formatValue, -1);
  if (!shown.length && entries.length && emptyEl) {
    emptyEl.textContent = `Nothing recorded in the last ${range.label}.`;
  }
}

function scheduleLineChartRender() {
  if (!statsViewContainer || !statsViewContainer.classList.contains("is-active")) return;
  if (lineChartFrame) cancelAnimationFrame(lineChartFrame);
  lineChartFrame = requestAnimationFrame(() => {
    if (compilerSpeedCanvas) {
      drawRangedChart(
        compilerSpeedCanvas,
        [...compilerSpeedMetrics].reverse(),
        "value",
        compilerSpeedEmpty,
        chartValueFormatters.speed
      );
    }
    if (lineCountCanvas) {
      drawRangedChart(lineCountCanvas, compilerLineMetrics, "lines", lineCountEmpty, chartValueFormatters.lines);
    }
    if (testDurationCanvas) {
      drawRangedChart(
        testDurationCanvas,
        [...testDurationMetrics].reverse(),
        "value",
        testDurationEmpty,
        chartValueFormatters.tests
      );
    }
    if (buildDurationCanvas) {
      drawRangedChart(
        buildDurationCanvas,
        [...buildDurationMetrics].reverse(),
        "value",
        buildDurationEmpty,
        chartValueFormatters.builds
      );
    }
    lineChartFrame = null;
  });
}

// Hover on a chart: the point nearest the pointer (by x) is ringed, a guide
// line drops from it, and a tooltip shows its date and value. The chart keeps
// what it last drew on the canvas (canvas.__chart) so the hover can redraw it.
function attachChartHover(canvas) {
  if (canvas.__hoverAttached) return;
  canvas.__hoverAttached = true;
  // The tooltip lives on the page itself, not in the chart's container: the
  // statistics frame clips what overflows it, which cut off a tooltip above a
  // point near the top of a chart.
  const tooltip = document.createElement("div");
  tooltip.className = "chart-tooltip";
  tooltip.hidden = true;
  document.body.appendChild(tooltip);
  const hide = () => {
    tooltip.hidden = true;
    const chart = canvas.__chart;
    if (chart && chart.highlight !== -1) {
      drawMetricChart(canvas, chart.entries, chart.valueKey, chart.emptyEl, chart.formatValue, -1, chart.timeWindow);
    }
  };
  canvas.addEventListener("mouseleave", hide);
  canvas.addEventListener("mousemove", (event) => {
    const chart = canvas.__chart;
    if (!chart || !chart.points.length) return hide();
    const rect = canvas.getBoundingClientRect();
    const x = event.clientX - rect.left;
    let nearest = 0;
    for (let i = 1; i < chart.points.length; i++) {
      if (Math.abs(chart.points[i].x - x) < Math.abs(chart.points[nearest].x - x)) nearest = i;
    }
    if (chart.highlight !== nearest) {
      drawMetricChart(canvas, chart.entries, chart.valueKey, chart.emptyEl, chart.formatValue, nearest, chart.timeWindow);
    }
    const entry = chart.entries[nearest];
    const point = chart.points[nearest];
    const when = entry.timestamp ? new Date(entry.timestamp).toLocaleString() : "Unknown time";
    const value = entry.interpolated
      ? `${chart.formatValue ? chart.formatValue.axis(entry[chart.valueKey]) : Math.round(entry[chart.valueKey])} (estimated between two points)`
      : chart.formatValue ? chart.formatValue.point(entry) : String(entry[chart.valueKey]);
    tooltip.innerHTML = `<time>${when}</time><strong>${value}</strong>`;
    tooltip.hidden = false;
    // In window coordinates (position: fixed): centered over the point and
    // kept inside the window, above the point, or below it when the window
    // has no room above
    const width = tooltip.offsetWidth;
    const height = tooltip.offsetHeight;
    const pointX = rect.left + point.x;
    const pointY = rect.top + point.y;
    const left = Math.min(Math.max(pointX - width / 2, 4), window.innerWidth - width - 4);
    const above = pointY - 12 - height >= 4;
    tooltip.style.left = `${left}px`;
    tooltip.style.top = `${above ? pointY - 12 - height : pointY + 14}px`;
  });
}

function drawMetricChart(canvas, entries, valueKey, emptyEl, formatValue = null, highlight = -1, timeWindow = null) {
  if (!canvas) return;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  attachChartHover(canvas);
  if (!entries.length) {
    ctx.clearRect(0, 0, canvas.width, canvas.height);
    if (emptyEl) {
      emptyEl.style.display = "flex";
      // Use original text if available, or a generic one
      if (emptyEl.id === "line-count-empty") emptyEl.textContent = "No line counts recorded yet.";
      else if (emptyEl.id === "test-duration-empty") emptyEl.textContent = "No test runs recorded yet.";
      else if (emptyEl.id === "build-duration-empty") emptyEl.textContent = "No build runs recorded yet.";
      else if (emptyEl.id === "compiler-speed-empty") emptyEl.textContent = "No compiler speed recorded yet.";
    }
    canvas.__chart = { entries, valueKey, emptyEl, formatValue, points: [], highlight: -1, timeWindow };
    return;
  }
  if (emptyEl) {
    emptyEl.style.display = "none";
  }
  
  // Use a stable way to get dimensions
  const rect = canvas.getBoundingClientRect();
  const width = rect.width || 600;
  const height = rect.height || 260;
  
  const dpr = window.devicePixelRatio || 1;
  
  // Only update if dimensions actually changed to avoid cumulative scaling
  if (canvas.width !== Math.floor(width * dpr) || canvas.height !== Math.floor(height * dpr)) {
    canvas.width = Math.floor(width * dpr);
    canvas.height = Math.floor(height * dpr);
  }
  
  ctx.resetTransform();
  ctx.scale(dpr, dpr);
  ctx.clearRect(0, 0, width, height);
  
  // Room above the plot for the top value label, below it for the dates
  const padding = 24;
  const topPadding = 30;
  const bottomPadding = 30;
  const chartWidth = width - padding * 2;
  const chartHeight = height - topPadding - bottomPadding;
  const values = entries.map((entry) => entry[valueKey] ?? 0);
  const minValue = Math.min(...values);
  const maxValue = Math.max(...values);
  const range = Math.max(maxValue - minValue, 1);
  // x is TIME: a point sits at its date, so a month without runs is a month
  // of axis, not one step. Entries without a usable date fall back to their
  // order.
  const times = entries.map((entry) => Date.parse(entry.timestamp ?? ""));
  const timed = times.every((time) => Number.isFinite(time));
  // A chosen range spans its whole window; "All time" spans the data
  const firstTime = timed ? (timeWindow ? timeWindow.from : Math.min(...times)) : 0;
  const lastTime = timed ? (timeWindow ? timeWindow.to : Math.max(...times)) : 0;
  const timeSpan = lastTime - firstTime;
  const spacing = entries.length > 1 ? chartWidth / (entries.length - 1) : 0;
  const points = entries.map((entry, index) => {
    let x = padding + chartWidth / 2;
    if (timed && timeSpan > 0) x = padding + ((times[index] - firstTime) / timeSpan) * chartWidth;
    else if (entries.length > 1) x = padding + index * spacing;
    const normalized = (entry[valueKey] - minValue) / range;
    const y = topPadding + chartHeight - normalized * chartHeight;
    return { x, y };
  });
  ctx.strokeStyle = "rgba(154, 161, 185, 0.2)";
  ctx.lineWidth = 1;
  const gridLines = 4;
  for (let i = 0; i <= gridLines; i++) {
    const y = topPadding + (chartHeight / gridLines) * i;
    ctx.beginPath();
    ctx.moveTo(padding, y);
    ctx.lineTo(width - padding, y);
    ctx.stroke();
  }
  // The value range (top and bottom grid lines) and the date range
  ctx.fillStyle = "rgba(203, 213, 225, 0.75)";
  ctx.font = "11px system-ui, sans-serif";
  const axisLabel = (value) => (formatValue ? formatValue.axis(value) : String(Math.round(value)));
  // Values at the top and bottom grid lines, on the left; dates under the
  // axis at its two ends
  ctx.textAlign = "left";
  ctx.textBaseline = "bottom";
  ctx.fillText(axisLabel(maxValue), padding, topPadding - 6);
  ctx.fillText(axisLabel(minValue), padding + 4, topPadding + chartHeight - 4);
  if (timed) {
    const dateLabel = (time) => new Date(time).toLocaleDateString();
    ctx.textBaseline = "top";
    ctx.textAlign = "right";
    ctx.fillText(dateLabel(lastTime), width - padding, topPadding + chartHeight + 6);
    if (timeSpan > 0) {
      ctx.textAlign = "left";
      ctx.fillText(dateLabel(firstTime), padding, topPadding + chartHeight + 6);
    }
  }
  ctx.beginPath();
  points.forEach((point, index) => {
    if (index === 0) ctx.moveTo(point.x, point.y);
    else ctx.lineTo(point.x, point.y);
  });
  const strokeGradient = ctx.createLinearGradient(0, topPadding, 0, topPadding + chartHeight);
  strokeGradient.addColorStop(0, "rgba(125, 211, 252, 0.9)");
  strokeGradient.addColorStop(1, "rgba(125, 211, 252, 0.4)");
  ctx.lineWidth = 2;
  ctx.lineJoin = "round";
  ctx.lineCap = "round";
  ctx.strokeStyle = strokeGradient;
  ctx.stroke();
  ctx.lineTo(points[points.length - 1].x, topPadding + chartHeight);
  ctx.lineTo(points[0].x, topPadding + chartHeight);
  ctx.closePath();
  const fillGradient = ctx.createLinearGradient(0, topPadding, 0, topPadding + chartHeight);
  fillGradient.addColorStop(0, "rgba(125, 211, 252, 0.2)");
  fillGradient.addColorStop(1, "rgba(125, 211, 252, 0)");
  ctx.fillStyle = fillGradient;
  ctx.fill();
  ctx.fillStyle = "#7dd3fc";
  for (const [index, point] of points.entries()) {
    if (entries[index].interpolated) continue;   // the range's edge, not a measurement
    ctx.beginPath();
    ctx.arc(point.x, point.y, 3, 0, Math.PI * 2);
    ctx.fill();
  }
  if (highlight >= 0 && highlight < points.length) {
    const point = points[highlight];
    ctx.strokeStyle = "rgba(125, 211, 252, 0.45)";
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(point.x, topPadding);
    ctx.lineTo(point.x, topPadding + chartHeight);
    ctx.stroke();
    ctx.strokeStyle = "#e0f2fe";
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.arc(point.x, point.y, 6, 0, Math.PI * 2);
    ctx.stroke();
  }
  canvas.__chart = { entries, valueKey, emptyEl, formatValue, points, highlight, timeWindow };
}

function setActiveView(targetView) {
  const resolvedView = targetView ?? "compiler";
  // The example-collection tabs (examples / renderer2d / raytracer) all render
  // into the single shared "examples" view container (DRY).
  const isCollection = Object.prototype.hasOwnProperty.call(EXAMPLE_COLLECTIONS, resolvedView);
  const containerView = isCollection ? "examples" : resolvedView;
  viewToggleButtons.forEach((button) => {
    const isActive = button.dataset.viewTarget === resolvedView;
    button.classList.toggle("is-active", isActive);
    button.setAttribute("aria-selected", String(isActive));
  });
  appViews.forEach((viewEl) => {
    const isActive = viewEl.dataset.view === containerView;
    viewEl.classList.toggle("is-active", isActive);
  });
  if (isCollection) {
    applyExampleCollection(resolvedView);
    startExamplesBackgroundAnimation();
    return;
  }
  stopExamplesBackgroundAnimation();
  stopPerfLive();
  if (resolvedView === "statistics") {
    if (!statsViewLoaded) {
      statsViewLoaded = true;
      refreshStatisticsPanels();
    } else {
      scheduleLineChartRender();
    }
  } else if (resolvedView === "why") {
    renderReadme();
  } else if (resolvedView === "benchmarks") {
    loadBenchmarksPage();
  }
}

// ---- Benchmarks tab ---------------------------------------------------------
// Each suite's own generated page (benchmarks/<suite>/site), served by the
// devtools server under /benchmarks/<suite>/. The toolbar's buttons switch
// the suite (remembered across reloads). Loaded on first open only, so the
// iframe does not fetch a page while the tab is never visited. The frame is
// sized to the page's full height, so the dashboard scrolls the report like
// any other tab instead of nesting a second scrollbar; a ResizeObserver keeps
// the height right when the report reflows (window width).
const BENCHMARK_SUITES = {
  list_access: {
    title: "List access benchmark results",
    hint: "Rae vs C, Rust, JavaScript and Python. Regenerate with <code>benchmarks/list_access/run.sh</code>.",
  },
  physics_scaling: {
    title: "Physics scaling results",
    hint: "The playground pyramid on both physics tracks: step ms against bodies (1k-20k) and workers (1-8). Regenerate with <code>benchmarks/physics_scaling/run.sh</code>.",
  },
  // The server benchmarks are one suite with a page per phase
  servers_http: {
    page: "servers/http.html",
    title: "HTTP server benchmark results",
    hint: "Rae vs tuned Rust, Node and Bun: requests per second. Regenerate with <code>benchmarks/servers/run.sh</code> and <code>generateSite.py</code>.",
  },
  servers_webSocket: {
    page: "servers/webSocket.html",
    title: "WebSocket server benchmark results",
    hint: "Rae vs tuned Rust, Node and Bun: broadcast time as clients join. Regenerate with <code>benchmarks/servers/run.sh</code> and <code>generateSite.py</code>.",
  },
  servers_gameRoom: {
    page: "servers/gameRoom.html",
    title: "Game server benchmark results",
    hint: "Rae vs tuned Rust, Node and Bun: 30 Hz tick timing, 100-2000 players. Regenerate with <code>benchmarks/servers/run.sh</code> and <code>generateSite.py</code>.",
  },
};
const BENCHMARK_SUITE_KEY = "rae-devtools-benchmark-suite";
let benchmarksWired = false;
let benchmarksObserver = null;

function showBenchmarkSuite(suite) {
  const entry = BENCHMARK_SUITES[suite] ?? BENCHMARK_SUITES.list_access;
  const name = BENCHMARK_SUITES[suite] ? suite : "list_access";
  const frame = document.getElementById("benchmarks-frame");
  const link = document.getElementById("benchmarks-open");
  const hint = document.getElementById("benchmarks-hint");
  if (!frame) return;
  document.querySelectorAll("[data-benchmark-suite]").forEach((button) => {
    button.setAttribute("aria-selected", button.dataset.benchmarkSuite === name ? "true" : "false");
  });
  if (hint) hint.innerHTML = entry.hint;
  const src = `/benchmarks/${entry.page ?? `${name}/`}`;
  if (link) link.setAttribute("href", src);
  frame.setAttribute("title", entry.title);
  try {
    localStorage.setItem(BENCHMARK_SUITE_KEY, name);
  } catch (_) {
    // Storage may be unavailable; the choice just is not remembered
  }
  if (frame.getAttribute("src") !== src) frame.setAttribute("src", src);
}

function loadBenchmarksPage() {
  const frame = document.getElementById("benchmarks-frame");
  if (!frame) return;
  if (!benchmarksWired) {
    benchmarksWired = true;
    frame.addEventListener("load", () => {
      const doc = frame.contentDocument;
      if (!doc || !doc.documentElement) return;
      const fit = () => {
        frame.style.height = `${doc.documentElement.scrollHeight}px`;
      };
      fit();
      if (benchmarksObserver) benchmarksObserver.disconnect();
      if (typeof ResizeObserver === "function") {
        benchmarksObserver = new ResizeObserver(fit);
        benchmarksObserver.observe(doc.body);
      }
    });
    document.querySelectorAll("[data-benchmark-suite]").forEach((button) => {
      button.addEventListener("click", () => showBenchmarkSuite(button.dataset.benchmarkSuite));
    });
  }
  if (frame.getAttribute("src")) return;
  let saved = "list_access";
  try {
    saved = localStorage.getItem(BENCHMARK_SUITE_KEY) || "list_access";
  } catch (_) {
    // Storage may be unavailable; start on the first suite
  }
  showBenchmarkSuite(saved);
}

// ---- Stress tab (docs/stress-tests.md) --------------------------------------
//
// A stress case is an example record with origin "stress" and a `stress`
// block: the shelf it sits on (`handles` / `footgun`) and the outcome the
// runner holds it to. The tab shows the two shelves, a scoreboard, and for
// the selected case its README + "elsewhere" table; a run ends with a verdict
// line computed HERE the same way stress/run.sh computes it, so the page and
// the shell runner never disagree.
const STRESS_GROUP_HANDLES = "Rae handles it";
const STRESS_GROUP_FOOTGUN = "Rae still gets it wrong";
const STRESS_LAST_RUN_KEY = "rae-devtools-stress-last-run";

function stressVerdictBadge(verdict) {
  return verdict === "footgun"
    ? ' <span class="badge badge--footgun">footgun</span>'
    : ' <span class="badge badge--handles">handles</span>';
}

// The entry (Main.rae) first for a stress case — the pack file is not what
// the reader came for. Other examples keep their first listed file.
function defaultExampleFile(example) {
  if ((example.origin === "stress" || example.origin === "checks") && example.entry) {
    return example.entry;
  }
  return example.files[0]?.path ?? null;
}

// The same comparison as stress/run.sh, over the run's captured lines.
// Returns { kind: "handles" | "footgun" | "fixed" | "fail", line }.
//   handles  a `handles` case showed the good outcome
//   footgun  a `footgun` case still reproduces
//   fixed    a `footgun` case no longer reproduces — flip it (FIXED?)
//   fail     a `handles` case did not show the good outcome
function computeStressVerdict(stress, exitCode, lines, appStarted) {
  const expect = stress.expect;
  const own = lines.filter((l) => !/^@@RAE_/.test(l.text) && !/^[●◆⏱]/.test(l.text) && !/^--- /.test(l.text));
  const stdout = own.filter((l) => l.stream === "stdout").map((l) => l.text).join("\n");
  const stderr = own.filter((l) => l.stream === "stderr").map((l) => l.text).join("\n");
  let matched = true;
  let why = "";
  if (expect.outcome === "compile-error") {
    if (appStarted || exitCode === 0) {
      matched = false; why = "expected a compile error, the program compiled";
    } else if (!own.some((l) => l.text.includes(expect.diagnostic ?? ""))) {
      matched = false; why = `compile failed but not with "${expect.diagnostic}"`;
    } else {
      why = "compile error as expected";
    }
  } else {
    if (!appStarted) {
      matched = false; why = "did not compile";
    } else if (expect.exitCode !== undefined && exitCode !== expect.exitCode) {
      matched = false; why = `expected exit ${expect.exitCode}, got ${exitCode}`;
    } else if (expect.stdout !== undefined && stdout !== expect.stdout) {
      matched = false; why = `stdout differs: got ${stdout.slice(0, 100).replace(/\n/g, "|")}`;
    } else if (expect.stdoutMatches !== undefined && !new RegExp(expect.stdoutMatches, "m").test(stdout)) {
      matched = false; why = `stdout does not match /${expect.stdoutMatches}/: got ${stdout.slice(0, 100).replace(/\n/g, "|")}`;
    } else if (expect.stderr !== undefined && stderr !== expect.stderr) {
      matched = false; why = `stderr differs: got ${stderr.slice(0, 100).replace(/\n/g, "|")}`;
    } else if (expect.stderrMatches !== undefined && !new RegExp(expect.stderrMatches, "m").test(stderr)) {
      matched = false; why = `stderr does not match /${expect.stderrMatches}/: got ${stderr.slice(0, 100).replace(/\n/g, "|")}`;
    } else {
      why = `exit ${exitCode}, output as expected`;
    }
  }
  if (stress.verdict === "handles") {
    return matched
      ? { kind: "handles", line: `HANDLES — ${why}` }
      : { kind: "fail", line: `FAIL — ${why}` };
  }
  return matched
    ? { kind: "footgun", line: `FOOTGUN — still reproduces (${why})` }
    : { kind: "fixed", line: `FIXED? — ${why}. The foot gun no longer reproduces: move this case to verdict "handles", assert the fix in expect, fill in fixedBy.` };
}

function renderStressVerdictLine(verdict) {
  const panel = document.getElementById("example-stress-panel");
  if (!panel) return;
  let el = panel.querySelector(".stress-panel__verdict");
  if (!el) {
    el = document.createElement("p");
    el.className = "stress-panel__verdict";
    panel.appendChild(el);
  }
  el.className = `stress-panel__verdict stress-verdict stress-verdict--${verdict.kind}`;
  el.textContent = `last run: ${verdict.line}`;
}

// The scoreboard in the hero subtitle: the shelves' sizes from the packs,
// and the outcome of the last Run-all over the tab (kept in localStorage).
// THE PERF TAB'S LIVE PROGRAMS. While the Perf tab shows, the viewer's status (/api/perf/live) is
// read every 2 s into the heading: whether Rae Perf runs, its port, and each program streaming to
// it. "Open Rae Perf" runs the viewer (the tab's one example) as the Run button would.

function startPerfLive() {
  renderPerfLive();
  if (!perfLiveTimer) perfLiveTimer = setInterval(renderPerfLive, 2000);
}

function stopPerfLive() {
  if (perfLiveTimer) clearInterval(perfLiveTimer);
  perfLiveTimer = null;
}

async function renderPerfLive() {
  const subtitleEl = document.getElementById("examples-hero-subtitle");
  if (!subtitleEl || currentExampleCollection !== "perf") return;
  let status = { running: false, port: 0, sources: [] };
  try {
    const response = await fetch("/api/perf/live");
    if (response.ok) status = await response.json();
  } catch (_) { /* the server is away: shown as not running */ }
  if (currentExampleCollection !== "perf") return;
  subtitleEl.textContent = EXAMPLE_COLLECTIONS.perf.subtitle + " ";
  const live = document.createElement("div");
  live.className = "perf-live";
  if (!status.running) {
    const line = document.createElement("p");
    line.textContent = "Rae Perf is not running.";
    live.appendChild(line);
    const open = document.createElement("button");
    open.type = "button";
    open.className = "button";
    open.textContent = "Open Rae Perf";
    open.addEventListener("click", () => triggerExampleRun("run"));
    live.appendChild(open);
  } else {
    const line = document.createElement("p");
    const count = status.sources.length;
    line.textContent = `Rae Perf listens on port ${status.port}: ${count} program${count === 1 ? "" : "s"} streaming to it` +
      (count ? "; pick one in its Sources tab." : ".");
    live.appendChild(line);
    if (count) {
      const list = document.createElement("ul");
      for (const source of status.sources) {
        const item = document.createElement("li");
        const name = source.program || "a program (no header yet)";
        item.textContent = `${name} on ${source.machine || "?"}: ${source.blocks} blocks${source.ended ? ", ended" : ", live"}`;
        list.appendChild(item);
      }
      live.appendChild(list);
    }
  }
  subtitleEl.appendChild(live);
}

function renderStressScoreboard(visible) {
  const subtitleEl = document.getElementById("examples-hero-subtitle");
  if (!subtitleEl) return;
  const handles = visible.filter((e) => e.stress?.verdict === "handles").length;
  const footguns = visible.filter((e) => e.stress?.verdict === "footgun").length;
  let last = "";
  try {
    const saved = JSON.parse(localStorage.getItem(STRESS_LAST_RUN_KEY) ?? "null");
    if (saved?.at) {
      const when = new Date(saved.at).toISOString().slice(0, 10);
      last = ` · last run ${when}: ${saved.handles} handled, ${saved.footguns} still reproduce` +
        (saved.fixed ? `, ${saved.fixed} FIXED? to flip` : "") +
        (saved.failed ? `, ${saved.failed} failed` : "");
    }
  } catch (_) { /* no record */ }
  subtitleEl.textContent =
    `Rae handles ${handles} · still gets ${footguns} wrong${last}. ${EXAMPLE_COLLECTIONS.stress.subtitle}`;
}

function recordStressRun(results) {
  const counts = { at: Date.now(), handles: 0, footguns: 0, fixed: 0, failed: 0 };
  for (const r of results) {
    const kind = r.stressVerdict?.kind;
    if (kind === "handles") counts.handles++;
    else if (kind === "footgun") counts.footguns++;
    else if (kind === "fixed") counts.fixed++;
    else if (kind === "fail") counts.failed++;
  }
  try { localStorage.setItem(STRESS_LAST_RUN_KEY, JSON.stringify(counts)); } catch (_) { /* private mode */ }
}

// The case's README (rendered markdown) and the "elsewhere" table from its
// pack — a real table, the Rae row highlighted — above the source viewer.
async function renderStressPanel(example) {
  const panel = document.getElementById("example-stress-panel");
  if (!panel) return;
  if (!example?.stress) {
    panel.hidden = true;
    panel.innerHTML = "";
    stressPanelFor = null;
    return;
  }
  if (stressPanelFor === example.id) return;
  stressPanelFor = example.id;
  panel.hidden = false;
  const stress = example.stress;
  const expect = stress.expect;
  const expectText = expect.outcome === "compile-error"
    ? `compile error containing "${expect.diagnostic ?? ""}"`
    : [
        expect.exitCode !== undefined ? `exit ${expect.exitCode}` : null,
        expect.stdout !== undefined ? `stdout "${expect.stdout.replace(/\n/g, "⏎")}"` : null,
        expect.stdoutMatches !== undefined ? `stdout matches /${expect.stdoutMatches}/` : null,
        expect.stderr !== undefined ? (expect.stderr === "" ? "stderr empty" : `stderr "${expect.stderr}"`) : null,
        expect.stderrMatches !== undefined ? `stderr matches /${expect.stderrMatches}/` : null
      ].filter(Boolean).join(", ");
  const readmePath = example.entry.replace(/Main\.rae$/, "README.md");
  let readmeHtml = "";
  try {
    const res = await fetch(`/api/examples/source?path=${encodeURIComponent(readmePath)}`, { cache: "no-store" });
    if (res.ok) {
      const data = await res.json();
      readmeHtml = renderMarkdown(data.contents ?? "");
    }
  } catch (_) { /* no README */ }
  if (stressPanelFor !== example.id) return;   // the user moved on meanwhile
  const langs = Object.keys(stress.elsewhere);
  const rows = [
    `<tr class="is-rae"><th>Rae</th><td>${escapeHtml(expectText)}${stress.verdict === "footgun" ? " — <em>the current behavior, asserted</em>" : ""}</td></tr>`,
    ...langs.map((lang) => `<tr><th>${escapeHtml(lang)}</th><td>${escapeHtml(stress.elsewhere[lang])}</td></tr>`)
  ].join("");
  panel.innerHTML =
    `<div class="stress-panel__head">${stressVerdictBadge(stress.verdict)}` +
    `<span class="stress-panel__expect">expects: ${escapeHtml(expectText)}</span>` +
    (stress.fixedBy ? `<span class="stress-panel__fixed">fixed by ${escapeHtml(stress.fixedBy)}</span>` : "") +
    `</div>` +
    `<div class="stress-panel__readme readme">${readmeHtml}</div>` +
    `<table class="stress-elsewhere"><thead><tr><th>language</th><th>what this program does</th></tr></thead><tbody>${rows}</tbody></table>`;
}

// The "Why?" page renders the repo-root README.md (#640): markdown -> HTML with
// Rae code blocks syntax-highlighted (highlightRae) and the XKCD comic. Fetched
// once, then cached.
let readmeLoaded = false;
async function renderReadme() {
  if (!whyReadmeEl || readmeLoaded) return;
  readmeLoaded = true;
  try {
    // no-store: the README changes during development, and a heuristically
    // cached copy would keep showing stale content (e.g. an old image URL) even
    // after a reload. Always fetch the current file.
    const res = await fetch("/api/readme", { cache: "no-store" });
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    const md = await res.text();
    whyReadmeEl.innerHTML = renderMarkdown(md);
  } catch (err) {
    readmeLoaded = false; // let a later tab switch retry
    whyReadmeEl.innerHTML =
      `<p class="readme-loading">Could not load README.md (${escapeHtml(String(err))}).</p>`;
  }
}

// A compact markdown renderer for the README: headings, paragraphs, lists,
// fenced code blocks (Rae blocks highlighted via highlightRae, others escaped),
// images, links, and inline code/bold/italic. Deliberately small — the README
// is a controlled document, not arbitrary user markdown.
function renderMarkdown(md) {
  const lines = md.replace(/\r\n/g, "\n").split("\n");
  const out = [];
  let i = 0;
  let paragraph = [];
  let listItems = null;

  const flushParagraph = () => {
    if (paragraph.length) {
      out.push(`<p>${renderInline(paragraph.join(" "))}</p>`);
      paragraph = [];
    }
  };
  const flushList = () => {
    if (listItems) {
      out.push(`<ul>${listItems.map((it) => `<li>${renderInline(it)}</li>`).join("")}</ul>`);
      listItems = null;
    }
  };
  const flushAll = () => { flushParagraph(); flushList(); };

  while (i < lines.length) {
    const line = lines[i];

    // Fenced code block: ```lang ... ```
    const fence = line.match(/^```(\w*)\s*$/);
    if (fence) {
      flushAll();
      const lang = fence[1];
      const body = [];
      i += 1;
      while (i < lines.length && !/^```\s*$/.test(lines[i])) {
        body.push(lines[i]);
        i += 1;
      }
      i += 1; // skip closing fence
      const code = body.join("\n");
      const highlighted = lang === "rae" ? highlightRae(code) : escapeHtml(code);
      const langClass = lang ? ` data-lang="${escapeHtml(lang)}"` : "";
      out.push(`<pre class="source-code readme-code"${langClass}><code>${highlighted}</code></pre>`);
      continue;
    }

    // Heading: #..######
    const heading = line.match(/^(#{1,6})\s+(.*)$/);
    if (heading) {
      flushAll();
      const level = heading[1].length;
      out.push(`<h${level}>${renderInline(heading[2])}</h${level}>`);
      i += 1;
      continue;
    }

    // GFM table: a `|` row, a `|---|` separator row, then `|` rows. The
    // stress-case READMEs carry their "elsewhere" table this way.
    if (/^\s*\|/.test(line) && i + 1 < lines.length && /^\s*\|?\s*:?-{2,}/.test(lines[i + 1])) {
      flushAll();
      const cells = (row) => row.trim().replace(/^\||\|$/g, "").split("|").map((c) => renderInline(c.trim()));
      const head = cells(line);
      i += 2;
      const body = [];
      while (i < lines.length && /^\s*\|/.test(lines[i])) {
        body.push(cells(lines[i]));
        i += 1;
      }
      out.push(
        `<table class="readme-table"><thead><tr>${head.map((h) => `<th>${h}</th>`).join("")}</tr></thead>` +
        `<tbody>${body.map((r) => `<tr>${r.map((c) => `<td>${c}</td>`).join("")}</tr>`).join("")}</tbody></table>`
      );
      continue;
    }

    // Unordered list item.
    const li = line.match(/^[-*]\s+(.*)$/);
    if (li) {
      flushParagraph();
      if (!listItems) listItems = [];
      listItems.push(li[1]);
      i += 1;
      continue;
    }

    // Blank line ends the current block.
    if (/^\s*$/.test(line)) {
      flushAll();
      i += 1;
      continue;
    }

    // Otherwise: paragraph text (accumulate).
    flushList();
    paragraph.push(line);
    i += 1;
  }
  flushAll();
  return out.join("\n");
}

// Inline markdown: images, links, inline code, bold, italic. Code spans are
// extracted first so their contents are not re-parsed, then re-inserted.
function renderInline(text) {
  const codeSpans = [];
  let s = text.replace(/`([^`]+)`/g, (_m, code) => {
    codeSpans.push(`<code>${escapeHtml(code)}</code>`);
    return ` ${codeSpans.length - 1} `;
  });
  s = escapeHtml(s);
  // Linked image: [![alt](img)](href)
  s = s.replace(/\[!\[([^\]]*)\]\(([^)]+)\)\]\(([^)]+)\)/g,
    (_m, alt, img, href) =>
      `<a href="${resolveReadmeUrl(href)}" target="_blank" rel="noopener"><img class="readme-img" alt="${alt}" src="${resolveReadmeUrl(img)}" /></a>`);
  // Image: ![alt](src)
  s = s.replace(/!\[([^\]]*)\]\(([^)]+)\)/g,
    (_m, alt, src) => `<img class="readme-img" alt="${alt}" src="${resolveReadmeUrl(src)}" />`);
  // Link: [text](href)
  s = s.replace(/\[([^\]]+)\]\(([^)]+)\)/g,
    (_m, label, href) => `<a href="${resolveReadmeUrl(href)}" target="_blank" rel="noopener">${label}</a>`);
  // Bold then italic.
  s = s.replace(/\*\*([^*]+)\*\*/g, "<strong>$1</strong>");
  s = s.replace(/(^|[^*])\*([^*]+)\*/g, "$1<em>$2</em>");
  // Restore code spans.
  s = s.replace(/ (\d+) /g, (_m, n) => codeSpans[Number(n)]);
  return s;
}

// README-relative asset paths (e.g. docs/screenshots/foo.png) load through the
// devtools' screenshot route; absolute URLs (the XKCD comic) pass through.
function resolveReadmeUrl(url) {
  if (/^(https?:)?\/\//.test(url) || url.startsWith("#") || url.startsWith("mailto:")) return url;
  const shot = url.match(/^docs\/screenshots\/(.+)$/);
  if (shot) return `/example-screenshot/${shot[1]}`;
  return url;
}

let showcaseLoaded = false;
let showcaseFiles = [];
let selectedShowcaseFile = null;

async function setupShowcase() {
  if (showcaseLoaded) return;
  
  if (!examples || !examples.length) {
    await loadExamples();
    loadExampleBuildStats();
  }
  
  const pong = examples.find((ex) => ex.id === "advanced_pong");
  if (!pong) {
    if (showcaseSourceCode) showcaseSourceCode.innerHTML = "<code>Advanced Pong example not found.</code>";
    return;
  }

  showcaseLoaded = true;
  showcaseFiles = pong.files;
  renderShowcaseFileList();

  if (showcaseFiles.length > 0) {
    selectShowcaseFile(showcaseFiles[0].path);
  }
}

function renderShowcaseFileList() {
  if (!showcaseFileList) return;
  showcaseFileList.innerHTML = "";
  showcaseFiles.forEach((file) => {
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = `showcase-file-btn${selectedShowcaseFile === file.path ? " is-active" : ""}`;
    btn.innerHTML = `<span>📄</span> ${file.name}`;
    btn.onclick = () => selectShowcaseFile(file.path);
    showcaseFileList.appendChild(btn);
  });
}

async function selectShowcaseFile(path) {
  selectedShowcaseFile = path;
  if (showcaseSourceTitle) showcaseSourceTitle.textContent = path;
  renderShowcaseFileList();

  try {
    const response = await fetch(`/api/examples/source?path=${encodeURIComponent(path)}`);
    if (!response.ok) throw new Error("HTTP error");
    const data = await response.json();
    const contents = data.contents ?? "";
    if (showcaseSourceCode) showcaseSourceCode.innerHTML = `<code>${highlightRae(contents)}</code>`;
  } catch (err) {
    if (showcaseSourceCode) showcaseSourceCode.innerHTML = "<code>Failed to load source.</code>";
  }
}

showcaseWatchBtn?.addEventListener("click", () => {
  const pong = examples.find((ex) => ex.id === "advanced_pong");
  if (!pong) return;

  selectedExampleId = pong.id;
  selectedExampleFile = pong.entry;
  setActiveView("compiler");
  triggerExampleRun("watch", "live");
});

async function loadTestFileTree(options = {}) {
  try {
    const [filesRes, historyRes] = await Promise.all([
      fetch("/api/tests/files"),
      fetch("/api/tests/history")
    ]);
    
    if (!filesRes.ok) throw new Error(`Files HTTP ${filesRes.status}`);
    const filesData = await filesRes.json();
    testFilesTree = filesData.tree ?? [];
    
    if (historyRes.ok) {
      testHistory = await historyRes.json();
    }
    
    updateKnownTests(testFilesTree);
  } catch (error) {
    recordError("Test files", getErrorMessage(error));
  } finally {
    scheduleTestTreeRefresh();
  }
}

function scheduleTestTreeRefresh() {
  if (testTreeRefreshTimer) clearTimeout(testTreeRefreshTimer);
  testTreeRefreshTimer = setTimeout(() => loadTestFileTree({ silent: true }), TEST_TREE_REFRESH_MS);
}

function updateKnownTests(nodes) {
  const flattened = flattenTestNodes(nodes);
  knownTests = new Map(flattened.map((node) => [node.name, node]));
  buildTestDirectoryIndex(nodes);
  if (selectedTestName && !knownTests.has(selectedTestName) && !testCases.has(selectedTestName)) {
    selectedTestName = null;
    selectedTestFile = null;
  } else if (selectedTestName && knownTests.has(selectedTestName)) {
    selectedTestFile = knownTests.get(selectedTestName)?.path ?? null;
  }
  renderTestList();
  renderTestFilesList();
  loadSelectedTestSource();
}

function flattenTestNodes(nodes = [], prefix = "") {
  const files = [];
  nodes.forEach((node) => {
    if (node.type === "file") {
      if (node.name.endsWith(".rae")) {
        files.push({
          name: deriveTestName(node.name),
          path: node.path
        });
      }
    } else if (node.children?.length) {
      files.push(...flattenTestNodes(node.children, `${prefix}${node.name}/`));
    }
  });
  return files;
}

function deriveTestName(filename) {
  return filename.replace(/\.[^.]+$/, "");
}

function buildTestDirectoryIndex(nodes = []) {
  testDirectoryMap = new Map();
  testDirectoryMap.set("", { type: "directory", path: "", children: nodes });
  indexTestDirectories(nodes);
}

function indexTestDirectories(nodes = []) {
  nodes.forEach((node) => {
    if (node.type === "directory") {
      testDirectoryMap.set(node.path, node);
      if (node.children?.length) {
        indexTestDirectories(node.children);
      }
    }
  });
}

function listFilesInDirectoryForPath(filePath) {
  const directoryPath =
    filePath && filePath.includes("/") ? filePath.slice(0, filePath.lastIndexOf("/")) : "";
  const directoryNode = testDirectoryMap.get(directoryPath);
  if (!directoryNode) return [];
  return directoryNode.children?.filter((child) => child.type === "file") ?? [];
}

async function loadTestSource(path) {
  if (!testSourceCode) return;
  selectedTestFile = path;
  testSourceTitle.textContent = path;
  testSourceCode.innerHTML = "<code>Loading source…</code>";
  try {
    const response = await fetch(`/api/tests/source?path=${encodeURIComponent(path)}`);
    if (!response.ok) throw new Error(`HTTP ${response.status}`);
    const data = await response.json();
    selectedTestSource = data.contents ?? "";
    renderTestSource();
  } catch (error) {
    console.error("Failed to load test source", error);
    recordError("Test source", getErrorMessage(error));
    selectedTestSource = "";
    testSourceCode.innerHTML = "<code>Failed to load file.</code>";
  }
}

function renderTestSource() {
  if (!testSourceCode) return;
  if (!selectedTestSource) {
    testSourceCode.innerHTML = "<code>No file selected.</code>";
    return;
  }
  const isRae = selectedTestFile?.toLowerCase().endsWith(".rae");
  const isPack = selectedTestFile?.toLowerCase().endsWith(".raepack");
  const highlighted = (isRae || isPack) ? highlightRae(selectedTestSource, isPack) : escapeHtml(selectedTestSource);
  testSourceCode.innerHTML = `<code>${highlighted}</code>`;
}

function loadSelectedTestSource() {
  if (!testSourceCode || !testSourceTitle) return;
  if (!selectedTestName) {
    selectedTestSource = "";
    selectedTestFile = null;
    testSourceTitle.textContent = "Select a test";
    testSourceCode.innerHTML = "<code>No file selected.</code>";
    return;
  }
  ensureSelectedTestFile();
  renderTestFilesList();
  if (!selectedTestFile) {
    selectedTestSource = "";
    testSourceTitle.textContent = `${selectedTestName}.rae`;
    testSourceCode.innerHTML = "<code>Source file not found yet.</code>";
    return;
  }
  loadTestSource(selectedTestFile);
}

function ensureSelectedTestFile() {
  if (!selectedTestName) {
    selectedTestFile = null;
    return;
  }
  if (!selectedTestFile) {
    selectedTestFile = knownTests.get(selectedTestName)?.path ?? null;
  }
  if (!selectedTestFile) return;
  const files = listFilesInDirectoryForPath(selectedTestFile);
  if (!files.length) {
    return;
  }
  if (!files.some((file) => file.path === selectedTestFile)) {
    const preferred = files.find((file) => file.name.endsWith(".rae")) ?? files[0];
    selectedTestFile = preferred?.path ?? selectedTestFile;
  }
}

function renderTestFilesList() {
  if (!testFilesList) return;
  testFilesList.innerHTML = "";
  if (!selectedTestName) {
    const placeholder = document.createElement("p");
    placeholder.className = "test-list-empty";
    placeholder.textContent = "Select a test to see files.";
    testFilesList.appendChild(placeholder);
    return;
  }
  ensureSelectedTestFile();
  if (!selectedTestFile) {
    const empty = document.createElement("p");
    empty.className = "test-list-empty";
    empty.textContent = "No source files found.";
    testFilesList.appendChild(empty);
    return;
  }
  const files = listFilesInDirectoryForPath(selectedTestFile);
  if (!files.length) {
    const empty = document.createElement("p");
    empty.className = "test-list-empty";
    empty.textContent = "No source files found.";
    testFilesList.appendChild(empty);
    return;
  }
  files.forEach((file) => {
    const button = document.createElement("button");
    button.type = "button";
    button.className = `test-file-btn${file.path === selectedTestFile ? " is-active" : ""}`;
    button.textContent = file.name;
    button.addEventListener("click", () => {
      if (selectedTestFile === file.path) return;
      selectedTestFile = file.path;
      loadTestSource(selectedTestFile);
      renderTestFilesList();
    });
    testFilesList.appendChild(button);
  });
}

function highlightRae(code, isPack = false) {
  const escaped = escapeHtml(code);
  if (!raeSyntax) {
    return escaped;
  }

  // 1. Extract tokens and replace them with placeholders
  const placeholders = [];
  const addPlaceholder = (match, type) => {
    const id = `___PH_${placeholders.length}___`; // Use triple underscores to be extra unique
    placeholders.push({ id, text: match, type });
    return id;
  };

  let result = escaped;

  // A. Comments
  const commentLineRegex = raeSyntax.comments?.line
    ? new RegExp(`${escapeRegex(raeSyntax.comments.line)}.*`, "gm")
    : /#.*$/gm;
  
  const commentBlockRegex =
    raeSyntax.comments?.block_start && raeSyntax.comments?.block_end
      ? new RegExp(
          `${escapeRegex(raeSyntax.comments.block_start)}[\\s\\S]*?${escapeRegex(
            raeSyntax.comments.block_end
          )}`,
          "gm"
        )
      : null;

  if (commentBlockRegex) {
    result = result.replace(commentBlockRegex, (match) => addPlaceholder(match, "tok-comment"));
  }
  result = result.replace(commentLineRegex, (match) => addPlaceholder(match, "tok-comment"));

  // B. Strings
  result = result.replace(/("(?:\\.|[^"])*")/g, (match) => addPlaceholder(match, "tok-string"));
  result = result.replace(/'(?:\\.|[^'])*'/g, (match) => addPlaceholder(match, "tok-string"));

  // C. Function Definitions (func name)
  // We match the whole thing but only placeholder the name and keyword separately to avoid eating spaces
  result = result.replace(/\b(func)\s+([a-zA-Z_]\w*)\b/g, (match, f, name) => {
      return `${addPlaceholder(f, "tok-keyword")} ${addPlaceholder(name, "tok-func-name")}`;
  });

  // D. Function Calls (name() - lookahead)
  result = result.replace(/\b([a-zA-Z_]\w*)(?=\s*\()/g, (match) => addPlaceholder(match, "tok-func-call"));

  // E. Parameter/Argument labels (name:)
  result = result.replace(/\b([a-zA-Z_]\w*)(?=:)/g, (match) => addPlaceholder(match, "tok-parameter"));

  // EE. Enum Member Access (Type.Member)
  result = result.replace(/\b([A-Z]\w*)\.([a-zA-Z_]\w*)\b/g, (match, type, member) => {
      return `${addPlaceholder(type, "tok-type")}.${addPlaceholder(member, "tok-enum-member")}`;
  });

  // F. Keywords, Types, and Modifiers
  const controlKeywords = ["if", "else", "loop", "in", "match", "case", "default", "ret", "spawn", "import", "export", "extern", "is"];
  const typeKeywords = ["Int", "Float", "Bool", "String", "Char", "List", "Array"];
  const modifierKeywords = ["view", "mod", "opt", "own", "pub", "priv", "pack", "live", "compiled", "hybrid"];
  const declarationKeywords = ["type", "enum", "def"]; // 'func' handled in Rule C
  const literalKeywords = ["true", "false", "none"];

  const allWords = [...controlKeywords, ...typeKeywords, ...modifierKeywords, ...declarationKeywords, ...literalKeywords];
  const wordRegex = new RegExp(`\\b(${allWords.join("|")})\\b`, "g");
  
  result = result.replace(wordRegex, (match) => {
      let type = "tok-keyword";
      if (typeKeywords.includes(match)) type = "tok-type";
      else if (modifierKeywords.includes(match)) type = "tok-modifier";
      else if (literalKeywords.includes(match)) type = "tok-number";
      return addPlaceholder(match, type);
  });

  // G. Operators
  const operatorRegex = /(=&gt;|=|\+\+|--|\+|-|\*|\/|%|&lt;=|&gt;=|&lt;|&gt;)/g;
  result = result.replace(operatorRegex, (match) => addPlaceholder(match, "tok-operator"));

  // H. Numbers
  result = result.replace(/\b(\d+(\.\d+)?)/g, (match) => addPlaceholder(match, "tok-number"));

  // 2. Restore placeholders
  // Important: replace in reverse order if they can be nested (not usually here but good practice)
  for (let i = placeholders.length - 1; i >= 0; i--) {
    const p = placeholders[i];
    const replacement = `<span class="${p.type}">${p.text}</span>`;
    result = result.split(p.id).join(replacement);
  }

  return result;
}

// Highlighter for `.raescene` files. They're strict JSON but carry
// Rae-UI semantics — object keys like `Layout` / `Shape` / `Sprite`
// are authored components, and certain string values like
// `"Horizontal"` / `"RoundedRect"` are enum members. The lists below
// MUST stay in sync with `lib/ui/registry.rae`:
//   * RAESCENE_COMPONENTS  ← `registeredComponentNames()` + "Children"
//   * RAESCENE_ENUMS       ← values matched by every `parse…` helper
// Adding a new component is a manual cross-edit; this file plus the
// two TextMate-style grammars under `rae/tools/editor/`. See README.
const RAESCENE_SCENE_KEYS = ["type", "version", "sceneId", "root", "nodes"];
const RAESCENE_COMPONENTS = [
  "Rect", "Size", "Layout", "Padding", "Margin", "SafeArea",
  "Align", "Offset", "Constraints", "OverflowPolicy",
  "TransformFx", "Sprite", "Text", "Shape", "Shadow", "Opacity",
  "PointerEvents", "HitArea", "OnClick", "Button", "Active",
  "EditorVisible", "EditorLocked",
  "Name", "PrimaryType", "NodeId", "SceneScope", "RuntimeOnly",
  "SceneInstance", "ImageSourceResolver", "TextBinding",
  "MaskShape", "DataRequest", "ListView",
  "BackgroundPan", "Carousel", "SmokeFx", "AnimFrames",
  "AnimTrigger", "WobbleFx",
  "Children"
];
const RAESCENE_ENUMS = [
  // SizeMode
  "Hug", "Fill", "Fixed",
  // LayoutType
  "Horizontal", "Vertical", "Grid", "Stack", "None",
  // AlignKind
  "Center", "End", "SpaceBetween", "Stretch", "Start",
  // ShapeKind / HitAreaKind / MaskKind
  "RoundedRect", "Circle", "Rect",
  // ScaleMode
  "Fit",
  // WrapWidthMode
  "NodeWidth",
  // ResolverMode
  "Random", "Hash", "Direct",
  // TextFormat
  "Number", "Percent1", "Coins", "HandRank", "Plain",
  // The `type` field's canonical value.
  "Scene"
];

function highlightRaescene(code) {
  // `escapeHtml` runs first so user-supplied text can't break the
  // surrounding HTML. That means by the time the regex passes run,
  // every original `"` has become `&quot;`. All quote-matching
  // patterns below operate on the escaped form.
  const escaped = escapeHtml(code);
  // Pre-compute once so the closures don't re-allocate it.
  const Q = "&quot;";
  // Body of a JSON string: any character that isn't part of a quote
  // entity, with `\\X` escapes treated as a single unit so `\"`
  // doesn't accidentally close the string.
  const STR_BODY = "(?:\\\\.|(?!&quot;).)*";

  const placeholders = [];
  const addPlaceholder = (match, type) => {
    const id = `___PH_${placeholders.length}___`;
    placeholders.push({ id, text: match, type });
    return id;
  };

  let result = escaped;

  // A. Comments. JSON-with-comments is convenient when hand-authoring;
  // strict-JSON files just won't match either form.
  result = result.replace(/\/\*[\s\S]*?\*\//g, (m) => addPlaceholder(m, "tok-comment"));
  result = result.replace(/\/\/.*$/gm, (m) => addPlaceholder(m, "tok-comment"));

  // B. Quoted KEYS (followed by a colon). Distinguish three classes:
  // scene-directive keys (`"type"`, `"version"`, …) → keyword,
  // component keys (`"Layout"`, `"Shape"`, …) → type,
  // everything else → parameter.
  const sceneKeyRegex = new RegExp(
    `(${Q}(?:${RAESCENE_SCENE_KEYS.join("|")})${Q})(\\s*:)`,
    "g"
  );
  result = result.replace(sceneKeyRegex, (m, key, colon) =>
    `${addPlaceholder(key, "tok-keyword")}${colon}`
  );

  const componentKeyRegex = new RegExp(
    `(${Q}(?:${RAESCENE_COMPONENTS.join("|")})${Q})(\\s*:)`,
    "g"
  );
  result = result.replace(componentKeyRegex, (m, key, colon) =>
    `${addPlaceholder(key, "tok-type")}${colon}`
  );

  // Catch-all object keys: any quoted string immediately followed by
  // `:`.
  const anyKeyRegex = new RegExp(`(${Q}${STR_BODY}${Q})(\\s*:)`, "g");
  result = result.replace(anyKeyRegex, (m, key, colon) =>
    `${addPlaceholder(key, "tok-parameter")}${colon}`
  );

  // C. Enum string VALUES — these are quoted strings (no colon
  // following). Keys were already consumed above into placeholders, so
  // what's left here is a value position.
  const enumValueRegex = new RegExp(`${Q}(?:${RAESCENE_ENUMS.join("|")})${Q}`, "g");
  result = result.replace(enumValueRegex, (m) => addPlaceholder(m, "tok-enum-member"));

  // D. Any remaining quoted strings — generic string values.
  const stringRegex = new RegExp(`${Q}${STR_BODY}${Q}`, "g");
  result = result.replace(stringRegex, (m) => addPlaceholder(m, "tok-string"));

  // E. true / false / null and numbers.
  result = result.replace(/\b(true|false|null)\b/g, (m) => addPlaceholder(m, "tok-number"));
  result = result.replace(/-?\b\d+(?:\.\d+)?(?:[eE][+-]?\d+)?\b/g, (m) =>
    addPlaceholder(m, "tok-number")
  );

  for (let i = placeholders.length - 1; i >= 0; i--) {
    const p = placeholders[i];
    const replacement = `<span class="${p.type}">${p.text}</span>`;
    result = result.split(p.id).join(replacement);
  }
  return result;
}

function setInspectorTab(tab) {
  inspectorTabs.forEach((button) => {
    const current = button.getAttribute("data-inspector-tab");
    if (current === tab) {
      button.classList.add("is-active");
    } else {
      button.classList.remove("is-active");
    }
  });
  document.querySelectorAll("[data-inspector-panel]").forEach((panel) => {
    const panelName = panel.getAttribute("data-inspector-panel");
    if (panelName === tab) {
      panel.classList.remove("is-hidden");
    } else {
      panel.classList.add("is-hidden");
    }
  });
  
  if (tab === "history") {
      renderTestHistory();
  }
}

function escapeRegex(str) {
  return str.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}

function recordError(source, message) {
  const entry = {
    source,
    message,
    timestamp: new Date().toISOString()
  };
  errorEntries.unshift(entry);
  if (errorEntries.length > 50) {
    errorEntries.pop();
  }
  updateErrorIndicator();
  renderErrorLog();
}

function updateErrorIndicator() {
  if (!errorIndicator) return;
  const count = errorEntries.length;
  if (count > 0) {
    errorIndicator.classList.add("has-errors");
    errorIndicator.setAttribute("title", `${count} error${count === 1 ? "" : "s"} — click to open log`);
    if (errorCount) errorCount.textContent = count > 99 ? "99+" : count.toString();
  } else {
    errorIndicator.classList.remove("has-errors");
    errorIndicator.setAttribute("title", "No errors — click to open log");
    if (errorCount) errorCount.textContent = "";
  }
}

function renderErrorLog() {
  if (!errorLogList || !errorLogEmpty) return;
  errorLogList.innerHTML = "";
  if (!errorEntries.length) {
    errorLogEmpty.style.display = "block";
    return;
  }
  errorLogEmpty.style.display = "none";

  errorEntries.forEach((entry) => {
    const item = document.createElement("li");
    item.className = "error-log-entry";

    const header = document.createElement("header");
    const source = document.createElement("strong");
    source.textContent = entry.source;
    const time = document.createElement("time");
    time.dateTime = entry.timestamp;
    time.textContent = new Date(entry.timestamp).toLocaleTimeString();
    header.appendChild(source);
    header.appendChild(time);

    const body = document.createElement("p");
    body.textContent = entry.message;

    item.appendChild(header);
    item.appendChild(body);
    errorLogList.appendChild(item);
  });
}

function toggleErrorModal(show) {
  if (!errorModal) return;
  if (show) {
    errorModal.classList.add("is-visible");
    errorModal.setAttribute("aria-hidden", "false");
  } else {
    errorModal.classList.remove("is-visible");
    errorModal.setAttribute("aria-hidden", "true");
  }
}

function getErrorMessage(error) {
  if (!error) return "Unknown error";
  if (typeof error === "string") return error;
  if (error instanceof Error) return error.message;
  if (typeof error === "object" && "message" in error) return String(error.message);
  return JSON.stringify(error);
}

function escapeHtml(text) {
  return text
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");
}

function initializeTargets(targets) {
  availableTargets = Array.isArray(targets) ? targets : [];
  renderExampleList();
  renderExampleDetail();
  updateExampleButtons();
}

function formatTargetShortLabel(target) {
  if (!target?.id) return "";
  return target.id.charAt(0).toUpperCase() + target.id.slice(1);
}

function describeExampleTargets(example) {
  const targets = getExampleTargetIds(example);
  if (!targets.length) return "No targets";
  return targets.join(", ");
}

// Render an example's display name. .raepack `name` fields are
// authored in sentence case ("Code hot reload demo"); examples without
// metadata fall back to the directory id like "27_file_locking", so we
// strip the numeric prefix, swap underscores for spaces, and uppercase
// the first letter to keep "File locking" consistent with the rest.
function formatExampleName(rawName) {
  if (typeof rawName !== "string" || rawName.length === 0) return rawName;
  const stripped = rawName.replace(/^\d+[_]/, "").replace(/_/g, " ");
  if (stripped.length === 0) return stripped;
  return stripped.charAt(0).toUpperCase() + stripped.slice(1);
}
// The example's number = the numeric prefix of its folder name / id
// (e.g. "53_raytracer_webgpu_text" -> "53"). Shown on titles so examples are
// easy to refer to. Returns null when the id has no numeric prefix.
function exampleNumber(example) {
  const m = (example && typeof example.id === "string") ? example.id.match(/^(\d+)/) : null;
  return m ? m[1] : null;
}
function setBuildStatus(label, modifierClass, targetLabel) {
  buildStatusChip.textContent = targetLabel ? `${label} · ${targetLabel}` : label;
  buildStatusChip.classList.remove("is-running", "is-success", "is-failure");
  if (modifierClass) {
    buildStatusChip.classList.add(modifierClass);
  }
}

// --- Compiler tab: one log stage, stepped (#963) -----------------------------
// Build log / Test log / Results share one terminal area; only one pane shows.
// The strip is clickable, and the view auto-follows a run by watching the two
// status chips (the only place app.js records run state): build running ->
// Build log, tests running -> Test log, tests finished -> Results (which then
// carries the green "All tests passing!" outline or the failures).
(() => {
  const stepButtons = document.querySelectorAll("[data-compiler-step]");
  const panes = document.querySelectorAll("[data-compiler-log]");
  if (!stepButtons.length || !panes.length) return;

  const showStep = (name) => {
    stepButtons.forEach((button) => {
      const active = button.getAttribute("data-compiler-step") === name;
      button.classList.toggle("is-active", active);
      button.setAttribute("aria-selected", active ? "true" : "false");
    });
    panes.forEach((pane) => {
      pane.classList.toggle("is-active", pane.getAttribute("data-compiler-log") === name);
    });
  };
  stepButtons.forEach((button) => {
    button.addEventListener("click", () => showStep(button.getAttribute("data-compiler-step")));
  });

  const resultsStep = document.querySelector('[data-compiler-step="results"]');
  const followChip = (chip, onRunning, onDone) => {
    if (!chip) return;
    new MutationObserver(() => {
      const classes = chip.classList;
      if (classes.contains("is-running")) onRunning();
      else if (classes.contains("is-success") || classes.contains("is-failure")) onDone(classes.contains("is-success"));
    }).observe(chip, { attributes: true, attributeFilter: ["class"] });
  };
  followChip(buildStatusChip, () => showStep("build"), () => {});
  followChip(
    testStatusChip,
    () => {
      showStep("test");
      resultsStep?.classList.remove("is-success", "is-failure");
    },
    (passed) => {
      showStep("results");
      resultsStep?.classList.toggle("is-success", passed);
      resultsStep?.classList.toggle("is-failure", !passed);
    }
  );
})();
