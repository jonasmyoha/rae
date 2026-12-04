# lib/LevelDb — reading a LevelDB folder

`lib/LevelDb` reads a LevelDB database folder whole, read-only, in Rae: no C library, no lock, nothing
written. It exists for one job: carrying data over from Chromium's localStorage, which an Android
WebView keeps in `app_webview/Default/Local Storage/leveldb` inside the app's data (Chrome:
`<profile>/Local Storage/leveldb`).

```rae
open LevelDb

let contents: LevelDbContents = levelDbRead(folder: "{appData}/app_webview/Default/Local Storage/leveldb")
if not contents.ok { log(contents.error) }
loop let item: LocalStorageItem in chromiumLocalStorage(contents: contents) {
  log("{item.origin} {item.key} = {item.value}")
}
```

## What it reads (github.com/google/leveldb, doc/)

- `CURRENT` names the MANIFEST. The MANIFEST is a log of version edits: the live tables (added, tag 7,
  minus deleted, tag 6) and the log number (tag 2; tag 9 the previous one). An edit with a tag this
  reader does not know stops it with an error rather than guessing.
- The `.log` files from that number on: 32 KB blocks of records (FULL, or FIRST/MIDDLE/LAST), each a
  write batch: a sequence number, a count, then values (type 1, key and value) and deletions (type 0).
  The CRCs are not checked; a torn last record is cut off by its length.
- The live `.ldb` (or `.sst`) tables: the footer's index block, each data block raw or
  Snappy-compressed (`lib/Snappy`, a Rae decoder of Snappy's raw block format), entries
  prefix-compressed, each key the user's key plus 8 bytes of sequence and type.
- Every change is gathered; for each key the highest sequence wins, and a key whose newest change is a
  deletion is gone. `LevelDbContents.records` are the live keys and values in LevelDB's order (bytes
  compared unsigned); `tables` and `logs` say how many files were read.

A table or log that is not live (an old file a crash left) is not read, since its values may be stale.
Reading a folder while a program writes it can miss the last writes; for a migration, read it when the
WebView is not running (before the first web view is made) or copy the folder first.

## Chromium's localStorage

`chromiumLocalStorage(contents:)` turns the records into `LocalStorageItem { origin, key, value }`.
An item's LevelDB key is `_`, the origin (`https://example.org`, `file://`, a WebView's
`http://localhost`), a 0 byte, then the key's text; the value is the text. Each text starts with a
byte saying how it is kept: 0 UTF-16 little-endian (`String.fromUtf16Le`), 1 Latin-1
(`String.fromLatin1`): Chromium keeps a text Latin-1 when every character fits, so "Åsa Öberg" is
Latin-1 and "ключ" or one with an emoji is UTF-16. `VERSION`, `META:<origin>` and
`METAACCESS:<origin>` are Chromium's own and are skipped.

## The check

Case 1743 reads a folder Chrome 158 wrote (headless, a fresh profile, a page on
`http://127.0.0.1:8765`): a first visit set eleven items, four of them about a megabyte each; Chromium
turned that log into a Snappy-compressed table when it reopened the database; a second visit deleted
four items, changed one and added one, in the next `.log`. It reads back the eight live items, the
deleted ones gone and the changed one at its new value, in both encodings (0.17 s with a release
build). Desktop Chrome and an Android WebView share this storage code; a folder from an Android
WebView was not tried.
