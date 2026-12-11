# Controller support

ScreenShare reads one selected physical controller on each granted viewer and creates one independent
Xbox 360-compatible virtual controller for that viewer on the host. Viewer capture supports
Xbox/XInput controllers plus native DualShock 4, DualSense, and DualSense Edge HID input over USB or
Bluetooth. The PlayStation path uses Windows' built-in HID APIs and requires no DS4Windows, Steam
Input, or additional driver. The host's physical controller is not intercepted or hidden. Mouse and
keyboard remain exclusive capabilities, while gamepads may be granted to multiple viewers.

Core PlayStation controls are translated to the equivalent Xbox layout: Cross/Circle/Square/Triangle
become A/B/X/Y, Share/Create and Options become Back and Start, and sticks, triggers, shoulders,
stick clicks, and the directional pad retain their usual roles. Touchpad input, the PS button,
motion sensors, adaptive triggers, controller audio, lightbar control, and rumble remain out of scope.
Bluetooth input reports are CRC-checked before they are accepted.

## Installed controller runtime

The supported prerelease is `ScreenShare-Setup-*.exe`. ScreenShare Setup runs elevated and provisions
the hash-pinned, signed controller driver as part of installing or updating ScreenShare. The pinned
user-mode client is built from source and shipped beside the application. Users never download or
install a separate controller program, and launching ScreenShare never installs, updates, or repairs
the driver.

The portable ZIP deliberately does not provision a system driver. It can host controllers only on a
machine where a compatible driver is already present; otherwise gamepad grants are disabled while
screen sharing and mouse/keyboard control continue to work.

ViGEm is retired, so this packaged backend is for the v0.3 prerelease rather than the long-term public
release. The setup validates the exact driver artifact at build time and aborts if install-time
provisioning fails.

## Capacity and safety

The host counts local XInput controllers before creating virtual devices and always reserves at least
one of XInput's four player slots for local play. Therefore no more than three remote virtual pads are
granted, and fewer are allowed when multiple local controllers are already connected.

Each virtual device belongs to a stable viewer identity. Complete state snapshots are encrypted and
replay-protected by the existing control channel. After 300 ms without input,
the host submits neutral state while retaining the grant and virtual device.
A renewed input token rejects packets from before the gap and restarts the
viewer's controller reader; fresh input resumes without another host grant.
Use updated clients on both computers for the complete recovery behavior.
If neutralization fails, control is revoked and the device is released. Explicit
release, host revoke, panic hotkey, source changes, viewer disconnect, backend
failure and session shutdown still release the affected virtual device.

## Long-term signed backend

The backend interface allows replacement with a maintained commercial runtime or a ScreenShare-owned,
production-signed driver. A VHF implementation would provide standard HID gamepad behavior, but it
must be validated against XInput-only games before replacing the Xbox-compatible prerelease backend.
Any replacement keeps the same rule: driver lifecycle belongs to ScreenShare Setup and updates, never
normal application startup.

## Current room UI

Host viewer rows have independent mouse, keyboard and controller grant toggles.
No request is required; requests can also be accepted with their listed capabilities.
The viewer automatically detects a controller; a preferred device can be selected
in playback settings. Missing/unplugged devices send neutral state and retain
permission, resuming when a device is available. Focus loss pauses forwarding and
releases held input without cancelling permissions. Keyboard grants support display
and window capture. When a shared window loses focus, the host releases held keys
and mouse buttons and sends a neutral controller state. Viewers keep their permissions.
Returning focus resumes new input without replaying discarded events.
After minimizing a shared window, controller buttons held across restore must be
released before they can press again. Triggers and sticks rearm independently
when they return to their dead zones.
Temporary capture-geometry staleness also releases held desktop input and blocks
injection until fresh geometry returns, keeping ownership of the same source.
Source invalidation or identity changes still cancel control. The CLI keeps its explicit focused-preview consent
workflow; see [CLI controls](cli.md#cli-workflow).

Multi-controller native allocation remains a known failed qualification despite
passing injected tests. The GameSir Bluetooth repeated-grant reader fix passed
field checks. See [known limitations](known-limitations.md) before native driver tests.
