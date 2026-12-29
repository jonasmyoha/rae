import { statSync, existsSync, openSync, readSync, closeSync } from "node:fs";
import { randomUUID } from "node:crypto";
import type { ServerEvent } from "../shared/types";
import { parseTestLine } from "./parsers/testsParser";
import type { StatsStore } from "./stats";

type BroadcastFn = (event: ServerEvent) => void;

// Explicit run-boundary sentinels the producer (compiler/tools/watch-tests.sh)
// writes into the shared log. When present they define the run's start/end
// exactly — no guessing. RUN_END also carries the real process exit code, so a
// crash that never prints a "Results:" summary is still reported as a failure.
const RUN_START = /^@@RAE_RUN_START (.+)@@$/;
const RUN_END = /^@@RAE_RUN_END exit=(-?\d+)@@$/;
// compiler/tools/compiler-speed.sh: the emit speed of the standard program.
// A marked run whose log has not grown for this long and whose watch-tests.sh is gone has ended
// without its RUN_END: a timeout's alarm or a kill stops the script before it writes one (it has no
// signal trap on purpose, so a timeout can stop `make test`), and the run looked live for ever.
export const DEAD_RUN_QUIET_MS = 30000;

// Is the producer of a marked run still alive? Its id is "<epoch seconds>-<pid>" (watch-tests.sh).
// True when the id has no pid or the process cannot be asked (another user's: EPERM).
export function runProducerAlive(runId: string): boolean {
  const pid = Number(/^\d+-(\d+)$/.exec(runId)?.[1] ?? NaN);
  if (!Number.isFinite(pid) || pid <= 0) return true;
  try {
    process.kill(pid, 0);
    return true;
  } catch (error: any) {
    return error?.code === "EPERM";
  }
}

const COMPILER_SPEED = /^@@RAE_COMPILER_SPEED@@ example=(\S+) lines=(\d+) emit_ms=(\d+) lines_per_s=(\d+)$/;

// Bridges an EXTERNAL test run (e.g. an agent running `make test >
// /tmp/rae-test-live.log`) into the devtools' live WebSocket test pipeline, so
// the official Test Runner UI shows the agent's run automatically — the two are
// decoupled by a shared log file, not by who started the run. Reuses the same
// parseTestLine + message shapes as the built-in spawn runner.
//
// Run boundaries come from RUN_START/RUN_END sentinels when the producer emits
// them (the normal path via watch-tests.sh). A bare, un-instrumented `make test
// > log` has no sentinels; for that we fall back to file replacement = new run
// and prolonged idle = run ended. The idle fallback is deliberately NOT used
// once a sentinel-driven run is active — an explicit RUN_END ends it instead,
// so a slow compile or a hung test is never misreported as "completed".
//
// A NEW FILE is seen by its first line, not only by the file getting
// shorter: watch-tests.sh empties the log and writes RAE_RUN_START, and when
// the run before was short (a one-case run) the new one can grow past the old
// size between two polls. Reading on from the old offset then missed the
// start marker, the run was taken for an un-instrumented one, and every
// silent stretch over the idle limit (the slow pre-suite checks) ended it —
// one suite run showed as a string of 6-10 s runs. The first line (the
// marker, with its run id) changes with every run, so it is compared each
// poll. A tailer started in the middle of a run (the devtools restarted)
// attaches to it, and a marked run's clock starts at the epoch in its marker.
export class TestLogTailer {
  private lastSize = 0;
  private headLine = "";
  private partial = "";
  private runId: string | null = null;
  private markerRun = false;
  private passed = 0;
  private failed = 0;
  // the distinct cases this run reported (PASS:/FAIL: lines): saved with the
  // run, the next run's "of ~N cases"
  private caseNames = new Set<string>();
  private startedAt = 0;
  private lastGrowth = 0;
  private timer: ReturnType<typeof setInterval> | null = null;
  private readonly idleMs = 6000;
  private readonly pollMs = 500;

  // deadQuietMs: how long a marked run's log is quiet before a dead producer ends it (checks pass less)
  constructor(
    private logPath: string,
    private broadcast: BroadcastFn,
    private stats?: StatsStore,
    private deadQuietMs = DEAD_RUN_QUIET_MS
  ) {}

  start() {
    if (this.timer) return;
    // Start from the current end so a stale completed log isn't replayed —
    // unless it holds a marked run that has not ended: attach to that one
    // (read it from the start, so its cases and its start time are known).
    try {
      const size = existsSync(this.logPath) ? statSync(this.logPath).size : 0;
      this.headLine = this.readHead(size);
      const live = RUN_START.test(this.headLine) && !/^@@RAE_RUN_END\b/m.test(this.read(0, size));
      this.lastSize = live ? 0 : size;
    } catch { this.lastSize = 0; this.headLine = ""; }
    this.timer = setInterval(() => this.poll(), this.pollMs);
    (this.timer as any)?.unref?.();
  }

  stop() { if (this.timer) { clearInterval(this.timer); this.timer = null; } }

  private poll() {
    let size = 0;
    try { size = existsSync(this.logPath) ? statSync(this.logPath).size : 0; } catch { return; }

    // A new file: shorter than what was read, or another first line (a new
    // run's RAE_RUN_START, written into the emptied log)
    const head = this.readHead(size);
    if (size < this.lastSize || (this.lastSize > 0 && head !== this.headLine)) {
      this.finishRun();
      this.lastSize = 0;
      this.partial = "";
    }
    this.headLine = head;
    if (size > this.lastSize) {
      const chunk = this.read(this.lastSize, size);
      this.lastSize = size;
      this.lastGrowth = Date.now();
      this.ingest(chunk);
    } else if (this.runId && !this.markerRun && Date.now() - this.lastGrowth > this.idleMs) {
      // Fallback only for un-instrumented producers: a sentinel-driven run
      // waits for its explicit RUN_END and is never ended by idle.
      this.finishRun();
    } else if (this.runId && this.markerRun && Date.now() - this.lastGrowth > this.deadQuietMs && !runProducerAlive(this.runId)) {
      // ...unless its watch-tests.sh is gone: killed before it wrote RUN_END
      this.finishRun(-1, true);
    }
  }

  // The file's first line (up to 200 bytes; "" while it is empty or the line
  // is not complete yet)
  private readHead(size: number): string {
    const text = this.read(0, Math.min(size, 200));
    const end = text.indexOf("\n");
    return end < 0 ? "" : text.slice(0, end);
  }

  private read(from: number, to: number): string {
    const len = to - from;
    if (len <= 0) return "";
    const fd = openSync(this.logPath, "r");
    try { const buf = Buffer.alloc(len); readSync(fd, buf, 0, len, from); return buf.toString("utf8"); }
    finally { closeSync(fd); }
  }

  private beginRun(id: string | null, marker: boolean) {
    if (this.runId) this.finishRun();   // close any dangling run first
    this.runId = id ?? randomUUID();
    this.markerRun = marker;
    this.passed = 0; this.failed = 0; this.caseNames = new Set(); this.startedAt = Date.now();
    // A marked run's id is "<epoch seconds>-<pid>" (watch-tests.sh): its
    // clock starts then, also when the tailer joins it late
    const epochMs = id ? Number(/^(\d+)-/.exec(id)?.[1] ?? NaN) * 1000 : NaN;
    if (marker && epochMs <= this.startedAt && this.startedAt - epochMs < 24 * 3600 * 1000) {
      this.startedAt = epochMs;
    }
    this.broadcast({ type: "test-run-started", runId: this.runId, mode: "all", command: "external", cwd: this.logPath, targetId: "external", targetLabel: "Agent run (live log)", timestamp: new Date().toISOString(), lastDurationMs: this.stats?.lastTestDurationMs() ?? null, lastCaseCount: this.stats?.lastTestCaseCount() ?? null });
  }

  private ingest(chunk: string) {
    this.partial += chunk;
    const lines = this.partial.split("\n");
    this.partial = lines.pop() ?? "";
    for (const raw of lines) {
      const line = raw.replace(/\r$/, "").trim();

      const startMatch = RUN_START.exec(line);
      if (startMatch) { this.beginRun(startMatch[1], true); continue; }
      const endMatch = RUN_END.exec(line);
      if (endMatch) { this.finishRun(Number(endMatch[1])); continue; }
      const speedMatch = COMPILER_SPEED.exec(line);
      if (speedMatch) {
        this.stats?.recordCompilerSpeed({
          exampleId: speedMatch[1]!,
          lines: Number(speedMatch[2]),
          emitMs: Number(speedMatch[3]),
          linesPerSecond: Number(speedMatch[4])
        });
        continue;
      }

      // Implicit start for un-instrumented producers (bare `make test > log`).
      if (!this.runId) this.beginRun(null, false);

      this.broadcast({ type: "test-run-output", runId: this.runId!, stream: "stdout", line, timestamp: new Date().toISOString() });
      const parsed = parseTestLine(line);
      if (!parsed) continue;
      if (parsed.type === "summary") {
        this.passed += parsed.passed; this.failed += parsed.failed;
        this.broadcast({ type: "test-summary", runId: this.runId!, passed: this.passed, failed: this.failed, timestamp: new Date().toISOString() });
      } else {
        const status = parsed.type === "test-pass" ? "pass" : parsed.type === "test-fail" ? "fail" : "error";
        const details = "details" in parsed ? parsed.details : undefined;
        this.caseNames.add(parsed.name);
        this.broadcast({ type: "test-case", runId: this.runId!, case: { name: parsed.name, status, details }, timestamp: new Date().toISOString() });
      }
    }
  }

  // exitCode from a RUN_END sentinel is authoritative; without one (idle/
  // truncation fallback) success is inferred from the failed-case count.
  // `killed`: the producer died without RUN_END; its partial time is not a run's, so not recorded.
  private finishRun(exitCode?: number, killed = false) {
    if (!this.runId) return;
    const rid = this.runId; const wholeSuite = this.markerRun && exitCode !== undefined;
    this.runId = null; this.markerRun = false;
    const success = exitCode === undefined ? this.failed === 0 : exitCode === 0;
    const durationMs = Date.now() - this.startedAt;
    this.broadcast({ type: "test-run-completed", runId: rid, exitCode: exitCode ?? (success ? 0 : 1), success, durationMs, targetId: "external", targetLabel: "Agent run (live log)", timestamp: new Date().toISOString() });
    // Persist the external run's timing into the same metrics store the
    // dashboard-initiated runs use, so the Statistics tab stays current whether
    // a run came from the button OR from an agent/CLI `watch-tests.sh` (#846).
    // Only meaningful runs count — a truncation/idle blip with no verdicts is
    // skipped so it can't overwrite today's real figure with a 0/0 entry.
    if (this.stats && !killed && this.passed + this.failed > 0) {
      this.stats.recordTestRun({ runId: rid, durationMs, success, passed: this.passed, failed: this.failed, ...(wholeSuite ? { cases: this.caseNames.size } : {}), targetId: "external", targetLabel: "Agent run (live log)" });
    }
  }
}
