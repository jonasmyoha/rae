import { spawn } from "node:child_process";
import path from "node:path";
import { randomUUID } from "node:crypto";
import type {
  ServerEvent,
  TestRunMode,
  TestRunCompletedMessage,
  TestRunErrorMessage,
  TestRunOutputMessage,
  TestRunStartedMessage,
  TestRunCaseMessage,
  TestRunSummaryMessage
} from "../shared/types";
import type { RaeDevtoolsConfig, TargetConfig } from "./config";
import { resolveTargetList } from "./config";
import { parseTestLine } from "./parsers/testsParser";
import type { StatsStore } from "./stats";
import { IS_WINDOWS, shellOptions, stopWindowsTree } from "./shell";

type BroadcastFn = (event: ServerEvent) => void;

type ActiveRun = {
  id: string;
  startedAt: number;
  // performance.now() at the start: a monotonic clock that stops while the
  // machine sleeps (mach_absolute_time on macOS), so a run that spanned a
  // closed lid reports the time it actually ran, not the wall-clock gap.
  startedClock: number;
  mode: TestRunMode;
  process: ReturnType<typeof spawn> | null;
  buffers: Record<"stdout" | "stderr", string>;
  summary?: { passed: number; failed: number };
  target: TargetConfig;
  targets: TargetConfig[];
  targetIndex: number;
  overallSuccess: boolean;
  batchLabel: string;
  summaryTotals: { passed: number; failed: number };
  disabledTests?: string;
  testName?: string;
  includeExamples?: boolean;
  parallel?: boolean;
};

export class TestRunner {
  private activeRun: ActiveRun | null = null;

  constructor(
    private config: RaeDevtoolsConfig,
    private broadcast: BroadcastFn,
    private stats?: StatsStore
  ) {}

  runTests(mode: TestRunMode = "all", targetId?: string, disabledTests?: string, testName?: string, includeExamples?: boolean, parallel: boolean = true) {
    if (this.activeRun) {
      this.broadcast({
        type: "server-status",
        timestamp: new Date().toISOString(),
        message: "Test run already in progress. Please wait for it to finish."
      });
      return;
    }

    const targets = resolveTargetList(this.config, targetId ? [targetId] : undefined);
    // A testCommand of "-" (or empty) means "tests disabled for this target" —
    // e.g. Live/Hybrid are demoted out of the gate (rae docs/live-vm-status.md),
    // and a "-" must NOT be executed as a shell command (`sh -c -`).
    const hasTests = (c: TargetConfig) => Boolean(c.testCommand) && c.testCommand!.trim() !== "-";
    const runnableTargets = targets.filter(hasTests);
    const skippedTargets = targets.filter((candidate) => !hasTests(candidate));
    skippedTargets.forEach((candidate) => {
      this.broadcast({
        type: "server-status",
        timestamp: new Date().toISOString(),
        message: `Target "${candidate.label}" is missing a testCommand. Skipping.`
      });
    });
    if (!runnableTargets.length) {
      this.broadcast({
        type: "server-status",
        timestamp: new Date().toISOString(),
        message: "No targets available for tests. Update config.json to enable test runs."
      });
      return;
    }

    const runId = randomUUID();
    const startedAt = Date.now();
    const startedClock = performance.now();
    const batchLabel = testName 
        ? `${testName} [${runnableTargets.map(t => t.label).join(", ")}]` 
        : runnableTargets.map((target) => target.label).join(" + ");

    const cwd = path.resolve(process.cwd(), this.config.compilerPath);
    this.activeRun = {
      id: runId,
      startedAt,
      startedClock,
      mode,
      target: runnableTargets[0],
      process: null,
      buffers: { stdout: "", stderr: "" },
      targets: runnableTargets,
      targetIndex: 0,
      overallSuccess: true,
      batchLabel,
      summaryTotals: { passed: 0, failed: 0 },
      disabledTests,
      testName,
      includeExamples,
      parallel
    };

    this.broadcast(
      createRunStartedMessage(runId, mode, batchLabel, cwd, this.stats?.lastTestDurationMs() ?? null,
        this.stats?.lastTestCaseCount() ?? null)
    );
    this.startNextTarget();
  }

  private startNextTarget() {
    if (!this.activeRun) return;
    const target = this.activeRun.targets[this.activeRun.targetIndex];
    if (!target || !target.testCommand) {
      this.finishBatch();
      return;
    }
    const cwd = path.resolve(process.cwd(), this.config.compilerPath);
    this.broadcastStatus(`[debug] Test target: ${target.id}`);
    this.broadcastStatus(`[debug] Test command: ${target.testCommand}`);
    this.broadcastStatus(`[debug] Test cwd: ${cwd}`);
    if (target.testCommand.includes("TARGET=")) {
      this.broadcastStatus("[debug] WARNING: testCommand includes TARGET= and will override the compiler binary name.");
    }

    this.broadcast({
      type: "test-run-output",
      runId: this.activeRun.id,
      stream: "stdout",
      line: `▶ [${target.label}] Test run started`,
      timestamp: new Date().toISOString()
    } satisfies TestRunOutputMessage);

    const env = { ...process.env };
    if (this.activeRun.disabledTests) {
      env.RAE_SKIP_TESTS = this.activeRun.disabledTests;
    }
    // Graphical example smoke tests are OFF unless the client opted in — they
    // build + render every 3D example and take minutes. The runners leave
    // them off by default and run them only with RAE_RUN_EXAMPLES=1.
    if (this.activeRun.includeExamples) {
      env.RAE_RUN_EXAMPLES = "1";
    }
    // #824/#846: the Makefile runs the unit cases in parallel BY DEFAULT, so
    // the common (ticked) case needs no env at all. When the user unticks the
    // toggle we force the serial runner with RAE_TEST_SEQUENTIAL=1. A
    // single-test run (testName) has no parallel form — the parallel script
    // just delegates a name argument to run_tests.sh — so neither is set.
    if (!this.activeRun.parallel && !this.activeRun.testName) {
      env.RAE_TEST_SEQUENTIAL = "1";
    }

    let command = target.testCommand;
    if (this.activeRun.testName) {
        command = `${target.testCommand} TEST=${this.activeRun.testName}`;
    }

    const child = spawn(command, {
      cwd,
      ...shellOptions(env),
      detached: !IS_WINDOWS,
      windowsHide: true
    });

    this.activeRun.target = target;
    this.activeRun.process = child;
    this.activeRun.buffers = { stdout: "", stderr: "" };

    child.stdout?.setEncoding("utf8");
    child.stderr?.setEncoding("utf8");

    child.stdout?.on("data", (chunk: string) => {
      this.flushLines(chunk, "stdout");
    });
    child.stderr?.on("data", (chunk: string) => {
      this.flushLines(chunk, "stderr");
    });

    child.on("error", (error) => {
      this.broadcastRunError(this.activeRun?.id ?? "", target, error);
      this.cleanupActiveRun();
    });

    child.on("close", (code) => {
      if (!this.activeRun) return;
      this.flushRemainingBuffers();
      const success = code === 0;
      if (!success) {
        this.activeRun.overallSuccess = false;
      }
      const exitLabel = code ?? "unknown";
      this.broadcast({
        type: "test-run-output",
        runId: this.activeRun.id,
        stream: success ? "stdout" : "stderr",
        line: `● [${target.label}] Test run finished (exit ${exitLabel})`,
        timestamp: new Date().toISOString()
      } satisfies TestRunOutputMessage);

      this.activeRun.targetIndex += 1;
      if (this.activeRun.targetIndex < this.activeRun.targets.length) {
        this.startNextTarget();
      } else {
        this.finishBatch();
      }
    });
  }

  isRunning(): boolean {
    return this.activeRun !== null;
  }

  private flushLines(chunk: string, stream: "stdout" | "stderr") {
    if (!this.activeRun) return;
    const buffer = this.activeRun.buffers[stream] + chunk;
    const lines = buffer.split(/\r?\n/);
    this.activeRun.buffers[stream] = lines.pop() ?? "";

    for (const line of lines) {
      if (!line.trim() && stream === "stdout") continue;
      const message: TestRunOutputMessage = {
        type: "test-run-output",
        runId: this.activeRun.id,
        stream,
        line,
        timestamp: new Date().toISOString()
      };
      this.broadcast(message);
      if (stream === "stdout") {
        this.handleParsedLine(line);
      }
    }
  }

  private flushRemainingBuffers() {
    if (!this.activeRun) return;
    for (const stream of ["stdout", "stderr"] as const) {
      const leftover = this.activeRun.buffers[stream];
      if (leftover) {
        const message: TestRunOutputMessage = {
          type: "test-run-output",
          runId: this.activeRun.id,
          stream,
          line: leftover,
          timestamp: new Date().toISOString()
        };
        this.broadcast(message);
        if (stream === "stdout") {
          this.handleParsedLine(leftover);
        }
      }
      this.activeRun.buffers[stream] = "";
    }
  }

  private finishBatch() {
    if (!this.activeRun) return;
    const durationMs = Math.round(performance.now() - this.activeRun.startedClock);
    const success = this.activeRun.overallSuccess;
    const payload: TestRunCompletedMessage = {
      type: "test-run-completed",
      runId: this.activeRun.id,
      exitCode: success ? 0 : 1,
      success,
      durationMs,
      targetId: "all",
      targetLabel: this.activeRun.batchLabel,
      timestamp: new Date().toISOString()
    };
    this.broadcast(payload);
    const summary = this.activeRun.summary ?? { passed: 0, failed: 0 };
    this.stats?.recordTestRun({
      runId: this.activeRun.id,
      durationMs,
      success,
      passed: summary.passed,
      failed: summary.failed,
      targetId: "all",
      targetLabel: this.activeRun.batchLabel
    });
    this.cleanupActiveRun();
  }

  private broadcastRunError(runId: string, target: TargetConfig, error: unknown) {
    const message: TestRunErrorMessage = {
      type: "test-run-error",
      runId,
      targetId: target.id,
      targetLabel: target.label,
      message: error instanceof Error ? error.message : String(error),
      timestamp: new Date().toISOString()
    };
    this.broadcast(message);
  }

  private broadcastStatus(message: string) {
    this.broadcast({
      type: "server-status",
      message,
      timestamp: new Date().toISOString()
    });
  }

  cleanupActiveRun() {
    this.activeRun = null;
  }

  async stopTests(targetId?: string): Promise<void> {
    const run = this.activeRun;
    if (run && run.process) {
      this.broadcastStatus(`Stopping test run ${run.id}...`);
      const pid = run.process.pid;
      if (pid) {
        try {
          // Kill the entire process group
          if (IS_WINDOWS) stopWindowsTree(pid, true);
          else process.kill(-pid, "SIGTERM");
        } catch (error) {
          console.warn("[tests] Failed to kill active process group", error);
        }
      }
    }

    // Always run the stop script to be sure
    const cwd = path.resolve(process.cwd(), this.config.compilerPath);
    const stopScript = "./compiler/tools/stop_tests_and_examples.sh";
    
    this.broadcastStatus("Running cleanup script...");
    
    return new Promise<void>((resolve) => {
      const child = spawn(`bash ${stopScript}`, {
        cwd,
        ...shellOptions(),
        windowsHide: true
      });

      child.on("error", (error) => {
        this.broadcastStatus(`Error running cleanup script: ${error.message}`);
        if (this.activeRun) this.cleanupActiveRun();
        resolve();
      });

      child.on("close", (code) => {
        this.broadcastStatus(`Cleanup script finished (exit ${code})`);
        if (this.activeRun) {
            this.cleanupActiveRun();
        }
        resolve();
      });
    });
  }

  private handleParsedLine(line: string) {
    if (!this.activeRun) return;
    const parsed = parseTestLine(line.trim());
    if (!parsed) return;

    if (parsed.type === "summary") {
      this.activeRun.summaryTotals.passed += parsed.passed;
      this.activeRun.summaryTotals.failed += parsed.failed;
      const summary: TestRunSummaryMessage = {
        type: "test-summary",
        runId: this.activeRun.id,
        passed: this.activeRun.summaryTotals.passed,
        failed: this.activeRun.summaryTotals.failed,
        timestamp: new Date().toISOString()
      };
      this.activeRun.summary = {
        passed: this.activeRun.summaryTotals.passed,
        failed: this.activeRun.summaryTotals.failed
      };
      this.broadcast(summary);
      return;
    }

    const details = "details" in parsed ? parsed.details : undefined;
    const caseMessage: TestRunCaseMessage = {
      type: "test-case",
      runId: this.activeRun.id,
      case: {
        name: parsed.name,
        status: parsed.type === "test-pass" ? "pass" : parsed.type === "test-fail" ? "fail" : "error",
        details
      },
      timestamp: new Date().toISOString()
    };
    this.broadcast(caseMessage);
  }
}

function createRunStartedMessage(
  runId: string,
  mode: TestRunMode,
  targetLabel: string,
  cwd: string,
  lastDurationMs: number | null,
  lastCaseCount: number | null
): TestRunStartedMessage {
  return {
    type: "test-run-started",
    runId,
    mode,
    command: "batch",
    targetId: "all",
    targetLabel,
    cwd,
    timestamp: new Date().toISOString(),
    lastDurationMs,
    lastCaseCount
  };
}
