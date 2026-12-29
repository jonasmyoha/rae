import { mkdirSync, readFileSync, writeFileSync, appendFileSync, existsSync } from "node:fs";
import path from "node:path";

type MetricMetadata = Record<string, unknown>;

export type RuntimeMetricEntry = {
  timestamp: string;
  metric_name: string;
  metric_value: number;
  metadata: MetricMetadata;
  /** Kept in the file but left out of the graphs and lists: an outlier
   * (a hung or overloaded run) marked by hand, with `hidden_reason`. */
  hidden?: boolean;
  hidden_reason?: string;
};

export type TestRunStats = {
  runId: string;
  durationMs: number;
  success: boolean;
  passed: number;
  failed: number;
  /** How many distinct cases (PASS:/FAIL: lines) a whole-suite run reported:
   * the next run's "212 of ~1719 cases". Left out for a run of one test. */
  cases?: number;
  targetId: string;
  targetLabel: string;
};

export type BuildRunStats = {
  runId: string;
  durationMs: number;
  success: boolean;
  command: string;
  targetId: string;
  targetLabel: string;
};

export type ExampleBuildStats = {
  runId: string;
  exampleId: string;
  entry: string;
  targetId: string;
  profile?: string;
  totalMs: number;
  emitMs: number;
  ccMs: number;
  lines: number;
  projectLines: number;
  modules: number;
  msPerKloc: number;
};

export class StatsStore {
  private metricsPath: string;

  constructor(metricsPath = path.resolve(process.cwd(), "data", "runtime_metrics.jsonl")) {
    this.metricsPath = metricsPath;
    mkdirSync(path.dirname(this.metricsPath), { recursive: true });
    if (!existsSync(this.metricsPath)) {
      writeFileSync(this.metricsPath, "");
    }
  }

  /** Append-only metrics file. Multiple entries per metric per day are possible
   * (one per call), but consumer code takes the latest entry per metric. This
   * design keeps the file append-only and avoids constant git status changes
   * from read-modify-write cycles. */
  record(metricName: string, metricValue: number, metadata: MetricMetadata = {}) {
    const newEntry: RuntimeMetricEntry = {
      timestamp: new Date().toISOString(),
      metric_name: metricName,
      metric_value: metricValue,
      metadata
    };
    appendFileSync(this.metricsPath, JSON.stringify(newEntry) + "\n");
  }

  recordTestRun(data: TestRunStats) {
    const metadata = {
      runId: data.runId,
      success: data.success,
      passed: data.passed,
      failed: data.failed,
      ...(data.cases !== undefined ? { cases: data.cases } : {}),
      targetId: data.targetId,
      targetLabel: data.targetLabel
    };
    this.record("tests.duration_ms", data.durationMs, metadata);
    this.record("tests.failed", data.failed, metadata);
    this.record("tests.passed", data.passed, metadata);
    if (data.cases !== undefined) this.record("tests.cases", data.cases, metadata);
  }

  recordBuildRun(data: BuildRunStats) {
    const metadata = {
      runId: data.runId,
      success: data.success,
      command: data.command,
      targetId: data.targetId,
      targetLabel: data.targetLabel
    };
    this.record("builds.duration_ms", data.durationMs, metadata);
    this.record("builds.success", data.success ? 1 : 0, metadata);
  }

  /** Per-example build timing from the compiler's @@RAE_BUILD_TIME@@ line: the
   * full build (emit + cc) and the size-normalized ms per 1,000 processed
   * lines. One entry is appended per example per build. */
  recordExampleBuild(data: ExampleBuildStats) {
    const metadata = {
      runId: data.runId,
      exampleId: data.exampleId,
      entry: data.entry,
      targetId: data.targetId,
      profile: data.profile,
      emitMs: data.emitMs,
      ccMs: data.ccMs,
      lines: data.lines,
      projectLines: data.projectLines,
      modules: data.modules
    };
    this.record("examples.build_ms", data.totalMs, metadata);
    this.record("examples.build_ms_per_kloc", data.msPerKloc, metadata);
  }

  /** The compiler's emit speed on the standard program
   * (compiler/tools/compiler-speed.sh), Rae source lines per second. */
  recordCompilerSpeed(data: { exampleId: string; lines: number; emitMs: number; linesPerSecond: number }) {
    this.record("compiler.lines_per_s", data.linesPerSecond, {
      exampleId: data.exampleId,
      lines: data.lines,
      emitMs: data.emitMs
    });
  }

  /** The latest recorded value of `metricName` for every example, keyed by
   * exampleId — what the Featured list shows next to each app. */
  latestPerExample(metricName: string) {
    const out: Record<string, { timestamp: string; value: number; metadata: MetricMetadata }> = {};
    for (const e of this.readAll()) {
      if (e.metric_name !== metricName) continue;
      const id = e.metadata?.exampleId;
      if (typeof id !== "string") continue;
      out[id] = { timestamp: e.timestamp, value: e.metric_value, metadata: e.metadata };
    }
    return out;
  }

  /** The duration of the most recent recorded test run, or null when none has
   * been recorded yet — the estimate the dashboard timer shows next to the
   * live elapsed time ("2:14 / last 5:50"), so a waiting user knows roughly
   * how long a run takes. Any recorded run counts, passed or failed: it is a
   * wall-clock expectation, not a promise. */
  lastTestDurationMs(): number | null {
    const runs = this.listRecentMetrics("tests.duration_ms", 1);
    return runs.length > 0 && Number.isFinite(runs[0]!.value) ? runs[0]!.value : null;
  }

  /** How many cases the most recent whole-suite run reported (its distinct
   * PASS:/FAIL: lines), or null before one has been recorded: the "of ~1719"
   * the dashboard shows while a run counts up, so the count has an end. A
   * rough figure by design: cases are added and removed between runs. */
  lastTestCaseCount(): number | null {
    const runs = this.listRecentMetrics("tests.cases", 1);
    return runs.length > 0 && Number.isFinite(runs[0]!.value) && runs[0]!.value > 0 ? runs[0]!.value : null;
  }

  listRecentMetrics(metricName: string, limit = 20) {
    const all = this.readAll();
    // By time, not file order: backfilled history is appended with its
    // original timestamps (scripts/backfill-compiler-speed.mjs).
    return all
      .filter(e => e.metric_name === metricName && !e.hidden)
      .sort((a, b) => (a.timestamp < b.timestamp ? -1 : a.timestamp > b.timestamp ? 1 : 0))
      .reverse()
      .slice(0, limit)
      .map(e => ({
        timestamp: e.timestamp,
        value: e.metric_value,
        metadata: e.metadata
      }));
  }

  private readAll(): RuntimeMetricEntry[] {
    try {
      const content = readFileSync(this.metricsPath, "utf-8");
      return content
        .split("\n")
        .filter(line => line.trim().length > 0)
        .map(line => JSON.parse(line));
    } catch {
      return [];
    }
  }
}
