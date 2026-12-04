# lib/Keychain

A small secret (bytes: a device's private key, a token) kept in the system
Keychain on iOS and macOS, by service and account name. Every failure is a
`KeychainError { kind, status, message }`: `notFound`, `duplicate`,
`authenticationFailed` (cancelled or failed Face ID / passcode),
`interactionNotAllowed`, `missingEntitlement`, `locked`, `unsupported`,
`other`, with the OSStatus and the system's words.

```rae
let stored: KeychainError = keychainStore(service: "org.example.sync", account: "device-key", secret: privateKey, requireUserPresence: false)
let read: KeychainRead = keychainRead(service: "org.example.sync", account: "device-key", options: keychainDefaultReadOptions())
if keychainFailed(error: read.error) { ... } else { use(read.bytes) }
let deleted: KeychainError = keychainDelete(service: "org.example.sync", account: "device-key")
```

- `keychainStore` replaces what was there (in either account form). Without
  `requireUserPresence` the secret is readable after the first unlock since
  boot (background sync can use it), by default on this device only: never
  synced to iCloud, not in a backup that restores to another device
  (`accessibility` below chooses otherwise).
- With `requireUserPresence`, each read asks for Face ID, Touch ID or the
  device passcode (`KeychainReadOptions.prompt` says why); the secret is
  readable while the device is unlocked, on this device only. A read with
  `interactive: false` fails with `interactionNotAllowed` instead of asking.
  On macOS such a secret lives in the data-protection keychain, which only a
  signed app with a keychain-access-groups entitlement may use: a command-line
  program gets `missingEntitlement`. (On iOS every app has it.)
- On Android the Android Keystore keeps it (below). Elsewhere every call answers `unsupported`.

### Android: the Android Keystore

On Android the same calls keep a secret encrypted with AES-GCM under a key that lives in the
Android Keystore: one 256-bit key a service (`rae.keychain.<service>`), made on the first store,
never exportable. The encrypted secret (a format byte, the 12-byte IV, the ciphertext and its tag;
the account name authenticated with it) is a file in the app's no-backup folder
(`Context.getNoBackupFilesDir()/raeKeychain/<service>/<account>`, both names in hex), written to a
new file and renamed over the old one. The Java is `tools/android/java/org/rae/app/RaeKeychain.java`,
reached through `compiler/runtime/runtime_keychain_android.h` (one JNI call a function).

- Back up nothing: Android's auto-backup and device-to-device transfer never copy the no-backup
  folder. That is deliberate. A Keystore key never leaves the phone, so a secret restored onto a new
  phone could not be decrypted there; an app that must keep a player's account across phones keeps
  it on its server (or signs in again), not in the Keychain. On a phone whose key is gone
  (the app's data cleared, restored elsewhere) a read answers `other` (errSecDecode, -26275).
- `accessibility` and `accountAsBytes` change nothing on Android (one account form; the item is
  this phone's only, as a ThisDeviceOnly one is), and `requireUserPresence` answers `unsupported`
  (asking for a fingerprint or the screen lock would need BiometricPrompt).
- `checks/keychainRestart`, run twice on the API 35 emulator (2026-12-04): the first run stores a
  secret (UTF-8 with an emoji) and reads it back; the second, a new process, finds it, deletes it
  and finds it gone. The same check passes on the Mac.

### Accessibility

`keychainStore(..., accessibility: KeychainAccessibility.afterFirstUnlock)` chooses when a secret
stored without `requireUserPresence` can be read (kSecAttrAccessible): `afterFirstUnlockThisDeviceOnly`
(the default), `afterFirstUnlock`, `whenUnlockedThisDeviceOnly`, `whenUnlocked`. The `ThisDeviceOnly`
forms are not in an encrypted backup restored onto another phone; the others are, so an app that
must keep its install id or session across a new phone stores with `afterFirstUnlock` (as a
Capacitor app's SwiftKeychainWrapper does).

### The account as a string or as bytes

A generic password's account (kSecAttrAccount) is usually a string. SwiftKeychainWrapper, the
Keychain plugin of common Capacitor apps, stores it as the key's UTF-8 bytes (CFData), with the same
bytes in kSecAttrGeneric, under the service `cap_sec` (older versions: the bundle id).
`keychainStore(..., accountAsBytes: true)` stores that way; `keychainRead` and `keychainDelete` look
for the account in both forms (the string first), and `keychainReadForm(..., accountAsBytes:)` reads
one form only.

Which form a query finds (checks/keychainBytesAccount, 2026-12-04):

| keychain | a query with a CFString account finds an item whose account is CFData |
|---|---|
| iOS (the iOS 18 Simulator: the data-protection keychain) | yes, and the other way round: the account matches by its bytes |
| macOS login keychain (`rae run`) | no: only the same form |

So on iOS the account form does not decide whether an app finds another app's items. When a new
app of the same bundle id does not find an older app's items, look at what does decide it: the
service (`cap_sec`, or the bundle id for older items), the keychain access group (the items belong to
the older app's application identifier, `<team id>.<bundle id>`: a new team id, or a plugin that used
its own `kSecAttrAccessGroup`, puts them out of reach), and the class (a generic password).

The C side, `compiler/runtime/runtime_keychain_apple.h` (platform reason:
Security.framework's SecItem calls take CoreFoundation dictionaries), is one
SecItem call per function; it is header-only and included only by programs
that import `Keychain`, which alone link `-framework Security`. Case 1291 runs
against the real login Keychain on macOS under a random account name (a new
binary per `rae run` would otherwise meet an earlier run's item, and macOS asks
before letting another program read it).

## A key in a file instead: `Sys.writeFilePrivate`

macOS asks a person before a new build of a command-line program may read a
Keychain item that an earlier build made. So a program that is rebuilt all the
time (SUMU's Mac Shell) keeps its key the way ssh does, as a file only its
owner can read:

```rae
let saved: Bool = writeFilePrivate(path: "{dataFolder}/device.key", content: seed)
if let mode: Int = fileMode(path: keyPath) { ... }   # privateFileMode, 0600 (384)
let narrowed: Bool = setFileMode(path: keyPath, mode: privateFileMode)
```

`writeFilePrivate` writes into a new file next to the target. That file is
created with mode 0600 from the start (`open` with `O_CREAT | O_EXCL` and
mode 0600, which the umask can only narrow), so the content is never readable
by others. It is synced and then renamed over the target. The target therefore
ends 0600 even when it existed with a wider mode, and a reader sees the old
content or all of the new one. `setFileMode` is `chmod`, and `fileMode`
answers the permission bits, or none for a missing file. All three are Rae
over one-call shims in `compiler/runtime/runtime_filesystem.c` (Linux and
macOS; case 1305).
