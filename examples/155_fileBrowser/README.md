# 155 — File browser

A file browser in columns, as one pane or a split view of two. The app is only wiring: the
browsers, their sidebar, search, preview, thumbnails, menus, drags and file operations are
`lib/ui/fileBrowser`; this folder adds the two panes (`FilePanes.rae`), the page and the theme.

```sh
compiler/bin/rae run examples/155_fileBrowser/Main.rae
```

## What to try

- **Columns:** a folder opens in the column to its right. The arrow keys walk, Return renames,
  Command-O (or a double click) opens a file with the system's program, Command-Backspace moves it
  to the trash and Command-Z undoes. The search field searches the folder and what is below it.
- **Split** (the button, or F3): a second pane, opened at the first one's folder. **Stacked** (F4)
  puts one above the other. Drag the line between them.
- **Tab** gives the keys to the other pane; the pane that has them has a blue edge.
- **F5** copies the selection into the other pane's folder, **F6** moves it there. Dragging rows
  from one pane to the other does the same (Alt copies, Command moves).
- Quit and start again: the panes, their folders, the divider, the column widths and the window's
  place come back. They are kept in `RAE_FILE_BROWSER_STATE_DIR` (`.rae` by default).

It waits for events when nothing moves (about 0 % CPU when idle, docs/ui-render-loop-performance.md).

## Its gate

`bash examples/155_fileBrowser/tools/gate.sh` (run by `make test-examples` too) drives the app by
its script (`GateScript.rae`, `RAE_FILE_BROWSER_SCRIPT=gate`) in a temporary folder it makes: into a
folder, split, copy to the other pane, rename, trash and undo, each step compared with
`tools/gate-expected.txt`, with a screenshot. `gate.sh memory` walks a tree of 60 folders of 300
files for a minute and checks that the memory levels off.

## How an app uses the parts

1. Keep a `FileBrowserSystems` (`createFileBrowsers()`) next to the `UiWorld`, and register the
   browser's scenes: `registerFileBrowserScenes(scenes: scenes)`.
2. Open a browser in a node of the page: `openFileBrowser(systems:, world:, uiSystems:, scenes:,
   host: node, root: folder, options: BrowserOptions { ... })`. A scene can also name one:
   `"Files": { "FileBrowser": { "root": "~" } }`. Two panes are two browsers in two nodes.
3. Each frame, after `updateUiInput`: `fileBrowserFrame(...)` with
   `fileBrowserFrameKeysFromDevice()` (`ui/fileBrowser/FileBrowserFrame`), then the layout
   (`runScheduledUiSystems`) and, for pictures, `thumbnailSystem` with a `ThumbnailCache`. Then
   `releaseDeadEntities(world:, uiSystems:)`: a column and its rows are entities, and without it the
   ones a closed column leaves are never reused (the tables keep growing as folders are walked).
4. Read the events it sends: `fileActivated` (open the files), `selectionChanged`, `folderOpened`,
   `operationDone`, `browserMenuChosen`, `pickAnswered`.
5. To remember a browser, save `fileBrowserState(...)` (it converts to JSON with `toJson()`) and
   give it back to `restoreFileBrowser(...)` after opening.
6. When idle, wait for events until `fileBrowserDeadline(systems:)`; a listing's answer wakes the
   loop by itself. At the end, `closeFileBrowsers(...)`.
