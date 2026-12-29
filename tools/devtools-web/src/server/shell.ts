// Running the config's shell commands, and stopping what they started, on every platform.
//
// The commands are POSIX shell text (`cd compiler && make`, `./compiler/bin/rae run ...`). On
// Windows they run in MSYS2's sh, the one the compiler uses too: $RAE_MSYS2, else C:/msys64.
import { spawn, spawnSync } from "node:child_process";
import { existsSync } from "node:fs";
import path from "node:path";

export const IS_WINDOWS = process.platform === "win32";

const MSYS2_ROOT = path.resolve(process.env.RAE_MSYS2 || "C:/msys64");
const WINDOWS_SHELL = path.join(MSYS2_ROOT, "usr", "bin", "sh.exe");

if (IS_WINDOWS && !existsSync(WINDOWS_SHELL)) {
  console.warn(
    `[shell] ${WINDOWS_SHELL} not found: builds and examples cannot start. Install MSYS2, or set RAE_MSYS2 to its folder.`
  );
}

/** The spawn options that run a command string in a POSIX shell. */
export function shellOptions(env: NodeJS.ProcessEnv = process.env) {
  if (!IS_WINDOWS) return { shell: true, env };
  // clang, make and the shell's own tools come first; Windows' PATH may be spelled `Path`
  const inherited: NodeJS.ProcessEnv = {};
  let searchPath = "";
  for (const [name, value] of Object.entries(env)) {
    if (name.toUpperCase() === "PATH") searchPath = value ?? "";
    else inherited[name] = value;
  }
  const tools = [path.join(MSYS2_ROOT, "clang64", "bin"), path.join(MSYS2_ROOT, "usr", "bin")];
  return {
    shell: WINDOWS_SHELL,
    env: { ...inherited, MSYSTEM: "CLANG64", PATH: [...tools, searchPath].join(";") }
  };
}

/** A path as the shell commands spell it, with `/`. */
export function shellPath(file: string): string {
  return IS_WINDOWS ? file.replace(/\\/g, "/") : file;
}

/** The compiler's file: rae, or rae.exe on Windows. */
export function executablePath(file: string): string {
  return IS_WINDOWS && !file.endsWith(".exe") ? `${file}.exe` : file;
}

/** Windows: the processes listening on a TCP port (other systems ask lsof). */
export function windowsPortListeners(port: number): number[] {
  const result = spawnSync("netstat", ["-ano", "-p", "TCP"], { encoding: "utf8", windowsHide: true });
  const listeners = new Set<number>();
  for (const line of (result.stdout ?? "").split(/\r?\n/)) {
    // the state's name is translated on some systems; a listener's remote address is always 0.0.0.0:0
    const [, local, remote, , pid] = line.trim().split(/\s+/);
    if (local?.endsWith(`:${port}`) && remote === "0.0.0.0:0" && Number(pid) > 0) listeners.add(Number(pid));
  }
  return [...listeners];
}

/** Windows: ends a process and everything it started. Without `force` a window is asked to
 * close, and a program with no window stays. */
export function stopWindowsTree(pid: number, force: boolean): void {
  const child = spawn("taskkill", ["/pid", String(pid), "/t", ...(force ? ["/f"] : [])], {
    stdio: "ignore",
    windowsHide: true
  });
  child.on("error", (error) => console.warn(`[shell] taskkill failed: ${error.message}`));
}
