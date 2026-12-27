# lib/Process

`Process` starts another program and talks to it through its stdin, stdout and stderr: a CLI
agent a server keeps running, a tool it runs once. macOS and Linux. An iOS app may not start
processes; there, and on Windows and in WASM, `processStart` answers "this system starts no
processes".

| function | what |
|---|---|
| `processStart(program, arguments, folder, environment, inheritEnvironment)` | a `ProcessStart`: `ok` and its `process`, or `error` (no such program, no such folder, …) |
| `processWrite(process, text)`, `processWriteBytes(process, bytes, offset)` | bytes taken by its stdin: fewer when the pipe is full (write the rest later), 0 when none fit now, -1 when its stdin is closed or the program has gone |
| `processCloseInput(process)` | its stdin closed: the program reads the end of its input |
| `processReadLines(process, stream)` | the whole lines that came on `ProcessStream.output` or `.errors` since the last read, without their line breaks; a part line waits for its end; at the stream's end (`outputEnded`, `errorsEnded`) what is left is its last line |
| `processInterrupt`, `processTerminate`, `processKill` | SIGINT, SIGTERM, SIGKILL to its process group; false when it has gone |
| `processExited(process)` | whether it has exited, without waiting; then `exitCode` is its code, or 128 + the signal that ended it (130 for SIGINT, 137 for SIGKILL) |
| `processClose(process)` | its pipes closed (it is not stopped: interrupt or kill it first) |

- **Its own process group.** A signal reaches the program and every process it started, as
  Ctrl-C in a terminal does. Its signal mask is empty and its handlers the defaults, whatever
  the caller had.
- **Where and with what.** `program` is found on PATH (or is a path). `folder` is its working
  folder ("" keeps the caller's). `environment` holds `NAME=value` entries laid over the caller's
  environment, or with `inheritEnvironment: false` the only ones it gets.
- **Nothing blocks.** The caller's ends of the pipes are non-blocking and closed in any program
  started later. A read gives what has come; a write what fits. So a frame never waits on a child.
  A write to a program that has gone answers -1 (SIGPIPE is ignored once a process has started).
- **A Poller watches it.** The pipes are file descriptors, as sockets are, so lib/net's Poller
  wakes the frame when one has something:
  `pollerWatch(poller: poller, socketId: SocketId { handle: process.output }, readable: true, writable: false)`.
  A server reads an agent's output the frame it comes, with no thread per child.
- **Collect its exit.** Ask `processExited` until it says true (a frame at a time, or after the
  output ended); until then the system keeps the exited program as a zombie.

Case 1800 starts a small script with arguments, a folder and an environment, writes lines to it,
reads them back (woken by a Poller), reads its stderr and exit code, and stops two more with
SIGINT and SIGKILL.
