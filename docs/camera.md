# lib/Camera

`Camera` is the device's camera for a Rae program: its access (asked once, answered later) and a
scanner that reads QR codes, showing the camera's picture over the window in a rectangle the
program leaves for it.

| function | what |
|---|---|
| `cameraAccess()` | `CameraAccess`: `notAsked`, `restricted`, `denied`, `allowed`, `unavailable` |
| `cameraAskAccess()` | ask the person (iOS shows the app's purpose string); the answer comes as a change |
| `createCameraWatch()`, `cameraChanged(watch)` | true once for every answer since the last call: the access answered, a new code read |
| `cameraScanStart(x, y, width, height)` | start reading QR codes, the picture at that rectangle (points from the window's top left); a `CameraScanResult` (`started`, or why not) |
| `cameraScanMove(...)`, `cameraScanStop()`, `cameraScanRunning()` | move the picture, stop, ask |
| `cameraScanTake()` | the newest code read since the last take, once ("" when none is new) |
| `cameraScanResultText(result)` | what a result means, for a person |

Every answer also wakes the frame loop (`EventLoop.wake`), so a program that waits for a code runs
no frames meanwhile. The picture is a layer over the window's own (the runtime's
`rae_gpu2d_host_layer`): nothing the program draws can cover it, so its layout leaves the
rectangle empty, and a screensaver or a dialog must not come over it while it shows.

On iOS and macOS this is AVFoundation (`compiler/runtime/runtime_camera_apple.h`): the default
video camera (the back camera on an iPhone), `AVCaptureMetadataOutput` for the QR codes, an
`AVCaptureVideoPreviewLayer`, the session started and stopped on a queue of its own. iOS asks with
the app's `NSCameraUsageDescription` (`RAE_IOS_CAMERA_USAGE` in `tools/ios`). macOS ends a program
that asks without one in its Info.plist, so there the scanner refuses (`notDeclared`) unless the
program's Info.plist declares it. Elsewhere the camera is `unavailable`. Case 1792 runs it with no
window (it refuses and says why, and asks nothing).
