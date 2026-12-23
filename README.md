# ObsCameraFix

An Adobe AIR native extension (ANE) for Windows that makes the OBS Virtual Camera send frames to AIR.

**Status: prototype.**

For Windows 10 and 11, in 32-bit and 64-bit AIR apps.

Tested on Windows 11 with AIR 51.5.1 (32-bit and 64-bit) and OBS 33.0.3 at 1920x1080. Built for Windows 10
as the oldest version, but not tested there yet. Publishing with
`NetStream` works.

## The problem

`Camera.getCamera()` finds the OBS Virtual Camera, but no frames arrive: `currentFPS` stays 0 and
`Event.VIDEO_FRAME` never fires ([airsdk/Adobe-Runtime-Support#2567](https://github.com/airsdk/Adobe-Runtime-Support/issues/2567)).

OBS offers its picture as NV12, I420 and YUY2. AIR selects the first one, NV12, and then fails to
connect it to its own video display.

## What the extension does

Windows loads the OBS camera into the AIR process as a COM object. `install()` replaces that object's
`IAMStreamConfig::SetFormat` function with one that asks for YUY2 whenever AIR asks for NV12.

It also fixes turning the camera off and on again. On a restart, AIR's own video input still offers the
format of the previous connection, with contents that are no longer valid, and ends up unconnected. The
extension hides that offer for the OBS camera, and removes the parts of the old connection that AIR leaves behind.

Only the memory of the running app changes. The OBS files, the registry and other cameras are not touched.

## Use

Add the extension to the application descriptor:

```xml
<supportedProfiles>extendedDesktop</supportedProfiles>
<extensions>
	<extensionID>me.whohacked.ane.ObsCameraFix</extensionID>
</extensions>
```

AIR does not allow extensions in `.air` files (adt error 112). Package the app with `-target native` (an `.exe`
installer) or `-target bundle` (a folder that includes the AIR runtime).

Call `install()` once, before the first `Camera.getCamera()`:

```actionscript
import me.whohacked.ane.ObsCameraFix;

trace(ObsCameraFix.install());
```

| Result | Meaning |
|---|---|
| `installed` | The fix is active |
| `noCamera` | OBS, or its virtual camera, is not installed |
| `unknownCamera` | The OBS camera is not built the way the fix expects; nothing was changed |
| `notSupported` | The extension could not be loaded |

## Build

Needs Visual Studio Build Tools (C++ compiler and Windows SDK), Java, and a Flex SDK combined with the AIR SDK.

```powershell
.\build.ps1 -Sdk C:\path\to\sdk
```

The result is `bin\ObsCameraFix.ane`. `bin\unpacked` is for `adl -extdir`.

## License

[MIT](LICENSE)
