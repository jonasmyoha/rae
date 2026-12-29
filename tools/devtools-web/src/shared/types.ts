export type ServerStatusMessage = {
  type: "server-status";
  message: string;
  timestamp: string;
};

export type ServerHeartbeatMessage = {
  type: "server-heartbeat";
  timestamp: string;
};

export type TargetInfoMessage = {
  id: string;
  label: string;
  shortLabel?: string;
  description?: string;
  supportsTests: boolean;
  supportsBuilds: boolean;
  supportsExampleRun: boolean;
  supportsExampleWatch: boolean;
  supportsExampleBuild: boolean;
};

export type ExampleCategory = {
  id: string;
  label: string;
  min: number;
  max: number;
};

export type ServerInfoMessage = {
  type: "server-info";
  version: string;
  startedAt: string;
  targets: TargetInfoMessage[];
  defaultTargetId: string;
  exampleCategories?: ExampleCategory[];
};

/** Coarse classification used by the devtools UI to decide which
 * viewer to show when a file is clicked. The server tags every file
 * during scan; the client doesn't re-derive from the extension. */
export type ExampleFileKind = "text" | "image" | "font" | "binary";

export type ExampleFileDescriptor = {
  path: string;
  name: string;
  /** "text" => readable source view; "image" => inline <img>;
   * "font" / "binary" => filesize + download link. */
  kind: ExampleFileKind;
  /** Bytes; populated for non-text files so the binary viewer can
   * show a size hint without an extra round trip. */
  size?: number;
};

export type ExampleActionDescriptor = {
  id: string;
  label: string;
  description?: string;
  targetId?: string;
};

export type ExampleDescriptor = {
  id: string;
  name: string;
  entry: string;
  files: ExampleFileDescriptor[];
  /** Absolute filesystem path to the example's folder (for terminal `cd`). */
  absolutePath?: string;
  description?: string;
  supportedTargets?: string[];
  defaultTargetId?: string;
  targetEntries?: Record<string, string>;
  actions?: ExampleActionDescriptor[];
  hidden?: boolean;
  category?: string;
  display?: { width: number; height: number };
  wasmRealThreads?: boolean;
  wasmWebApp?: boolean;
  /** Shown in the Featured tab in addition to its own category. */
  featured?: boolean;
  webgpu?: boolean;
  /** URL of the list/thumbnail screenshot (rae/docs/screenshots/<id>.png). */
  thumbnail?: string;
  /** URLs of all screenshots for the detail view, thumbnail first. */
  screenshots?: string[];
  /** Which root the record was scanned from. A "stress" record is a foot-gun
   * case (docs/stress-tests.md): its file paths are relative to the examples
   * root like every other record (`../stress/<id>/…`), and `stress` carries
   * the pack's verdict + expectation. A "checks" record is a hardware check
   * (checks/README.md), scanned the same way from `../checks/<id>/…`. */
  origin?: "examples" | "stress" | "checks";
  stress?: StressInfo;
};

/** The `stress` block of a stress case's pack — the verdict it sits on and
 * the outcome the runner (stress/run.sh) holds it to. */
export type StressInfo = {
  verdict: "handles" | "footgun";
  expect: {
    outcome: "compile-error" | "run";
    diagnostic?: string;
    exitCode?: number;
    stdout?: string;
    stdoutMatches?: string;
    stderr?: string;
    stderrMatches?: string;
  };
  /** What the same program does in other languages, keyed by language. */
  elsewhere: Record<string, string>;
  fixedBy?: string;
};

export type ExampleRunMode = "run" | "watch" | "build" | "action";

export type TestRunMode = "all" | "failed";
export type BuildCommandType = "build" | "clean" | "rebuild";

export type TestRunStartedMessage = {
  type: "test-run-started";
  runId: string;
  mode: TestRunMode;
  command: string;
  cwd: string;
  targetId: string;
  targetLabel: string;
  timestamp: string;
  /** Wall-clock duration of the last recorded test run (any outcome), so the
   * dashboard can show "elapsed / last" while this one runs; null until a
   * run has been recorded. */
  lastDurationMs: number | null;
  /** How many cases the last whole-suite run reported, so the dashboard can
   * show "212 of ~1719 cases" while this one runs; null until one is recorded. */
  lastCaseCount: number | null;
};

export type TestRunOutputMessage = {
  type: "test-run-output";
  runId: string;
  stream: "stdout" | "stderr";
  line: string;
  timestamp: string;
};

export type TestCaseResult = {
  name: string;
  status: "pass" | "fail" | "error";
  details?: string;
};

export type TestRunCaseMessage = {
  type: "test-case";
  runId: string;
  case: TestCaseResult;
  timestamp: string;
};

export type TestRunSummaryMessage = {
  type: "test-summary";
  runId: string;
  passed: number;
  failed: number;
  timestamp: string;
};

export type BuildRunStartedMessage = {
  type: "build-run-started";
  runId: string;
  command: BuildCommandType;
  targetId: string;
  targetLabel: string;
  timestamp: string;
};

export type BuildRunOutputMessage = {
  type: "build-run-output";
  runId: string;
  stream: "stdout" | "stderr";
  line: string;
  timestamp: string;
};

export type BuildRunCompletedMessage = {
  type: "build-run-completed";
  runId: string;
  command: BuildCommandType;
  exitCode: number | null;
  success: boolean;
  durationMs: number;
  targetId: string;
  targetLabel: string;
  timestamp: string;
};

export type BuildRunErrorMessage = {
  type: "build-run-error";
  runId: string;
  command: BuildCommandType;
  targetId: string;
  targetLabel: string;
  message: string;
  timestamp: string;
};

export type ExampleRunStartedMessage = {
  type: "example-run-started";
  runId: string;
  exampleId?: string;
  entry: string;
  mode: ExampleRunMode;
  targetId: string;
  targetLabel: string;
  actionId?: string;
  actionLabel?: string;
  timestamp: string;
};

export type ExampleRunOutputMessage = {
  type: "example-run-output";
  runId: string;
  exampleId?: string;
  entry: string;
  mode: ExampleRunMode;
  targetId: string;
  targetLabel: string;
  actionId?: string;
  actionLabel?: string;
  stream: "stdout" | "stderr";
  line: string;
  timestamp: string;
};

/** The compiler's `@@RAE_BUILD_TIME@@` line for one run, parsed by the server
 * (see compiler/src/main.c "Build timing"). Sent once per compiled build,
 * before the app starts; `msPerKloc` is totalMs per 1,000 processed lines. */
export type ExampleBuildTimingMessage = {
  type: "example-build-timing";
  runId: string;
  exampleId?: string;
  entry: string;
  targetId: string;
  totalMs: number;
  emitMs: number;
  ccMs: number;
  lines: number;
  projectLines: number;
  modules: number;
  msPerKloc: number;
  timestamp: string;
};

/** The compiler's `@@RAE_BUILD_PROGRESS@@` line (compiler/src/progress.h),
 * streamed every 500 ms and at each phase change while a build runs under
 * RAE_PROGRESS=lines: the phase it is in and its 0..1 completion estimate.
 * The raw line is NOT echoed as output — the client draws it as a bar. */
export type ExampleBuildProgressMessage = {
  type: "example-build-progress";
  runId: string;
  exampleId?: string;
  entry: string;
  phase: "load" | "sema" | "emit" | "cc";
  fraction: number;
  elapsedMs: number;
  timestamp: string;
};

/** The compiler's `@@RAE_APP_START@@` line: the build is done and the app
 * binary is now running. Lets a driver budget build and run separately. */
export type ExampleAppStartedMessage = {
  type: "example-app-started";
  runId: string;
  exampleId?: string;
  entry: string;
  timestamp: string;
};

export type ExampleRunCompletedMessage = {
  type: "example-run-completed";
  runId: string;
  exampleId?: string;
  entry: string;
  mode: ExampleRunMode;
  exitCode: number | null;
  success: boolean;
  durationMs: number;
  targetId: string;
  targetLabel: string;
  actionId?: string;
  actionLabel?: string;
  timestamp: string;
};

export type ExampleRunErrorMessage = {
  type: "example-run-error";
  runId: string;
  exampleId?: string;
  entry: string;
  mode: ExampleRunMode;
  targetId: string;
  targetLabel: string;
  actionId?: string;
  actionLabel?: string;
  message: string;
  timestamp: string;
};

export type ExampleRunArtifactsMessage = {
  type: "example-run-artifacts";
  runId: string;
  exampleId?: string;
  entry: string;
  mode: ExampleRunMode;
  targetId: string;
  targetLabel: string;
  actionId?: string;
  actionLabel?: string;
  files: Array<{ path: string; size: number; hash: string }>;
  timestamp: string;
};

// One entry of the live-run roster. The server owns the truth about which
// example processes are alive; the client mirrors this so the running-apps
// overlay survives tab switches and page reloads.
export type ExampleRunSummary = {
  runId: string;
  exampleId?: string;
  entry: string;
  mode: ExampleRunMode;
  targetId: string;
  targetLabel: string;
  actionId?: string;
  actionLabel?: string;
  startedAt: number;
};

export type ExampleRunsMessage = {
  type: "example-runs";
  runs: ExampleRunSummary[];
  timestamp: string;
};

export type TestRunCompletedMessage = {
  type: "test-run-completed";
  runId: string;
  exitCode: number | null;
  success: boolean;
  durationMs: number;
  targetId: string;
  targetLabel: string;
  timestamp: string;
};

export type TestRunErrorMessage = {
  type: "test-run-error";
  runId: string;
  targetId: string;
  targetLabel: string;
  message: string;
  timestamp: string;
};

export type ServerEvent =
  | ServerStatusMessage
  | ServerHeartbeatMessage
  | ServerInfoMessage
  | TestRunStartedMessage
  | TestRunOutputMessage
  | TestRunCaseMessage
  | TestRunSummaryMessage
  | TestRunCompletedMessage
  | TestRunErrorMessage
  | BuildRunStartedMessage
  | BuildRunOutputMessage
  | BuildRunCompletedMessage
  | BuildRunErrorMessage
  | ExampleRunStartedMessage
  | ExampleRunOutputMessage
  | ExampleBuildTimingMessage
  | ExampleBuildProgressMessage
  | ExampleAppStartedMessage
  | ExampleRunCompletedMessage
  | ExampleRunErrorMessage
  | ExampleRunArtifactsMessage
  | ExampleRunsMessage;

export type ClientHelloMessage = {
  type: "client-hello";
  version: string;
};

export type ClientRunTestsMessage = {
  type: "run-tests";
  mode?: TestRunMode;
  targetId?: string;
  disabledTests?: string;
  testName?: string;
  // Run the graphical example smoke tests too (slow: builds + renders every 3D
  // example). Defaults to false — the "Run all tests" button stays fast unless
  // the user opts in via the toggle. Ignored for single-test (testName) runs.
  includeExamples?: boolean;
  // Run the unit cases N at a time (compiler/tools/run_tests_parallel.sh via
  // `make test` + RAE_TEST_PARALLEL=1; #824: ~2.7x on 10 cores, identical
  // verdicts). Defaults to TRUE — the client's toggle is checked unless the user
  // unticks it (e.g. while something else is compiling). Ignored for
  // single-test (testName) runs, which have no parallel form.
  parallel?: boolean;
};

export type ClientRunBuildMessage = {
  type: "run-build";
  command: BuildCommandType;
  targetId?: string;
};

export type ClientRunExampleMessage = {
  type: "run-example";
  exampleId?: string;
  entry: string;
  targetId?: string;
  mode?: ExampleRunMode;
  watch?: boolean;
  actionId?: string;
};

export type ClientStopTestsMessage = {
  type: "stop-tests";
  targetId?: string;
};

export type ClientEvent =
  | ClientHelloMessage
  | ClientRunTestsMessage
  | ClientRunBuildMessage
  | ClientRunExampleMessage
  | ClientStopTestsMessage;
