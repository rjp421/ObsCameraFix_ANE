# ObsCameraFix

An Adobe AIR native extension (ANE) for Windows that makes the OBS Virtual Camera send frames to AIR.

**Status: prototype.**

## The problem

`Camera.getCamera()` finds the OBS Virtual Camera, but no frames arrive: `currentFPS` stays 0 and
`Event.VIDEO_FRAME` never fires ([airsdk/Adobe-Runtime-Support#2567](https://github.com/airsdk/Adobe-Runtime-Support/issues/2567)).

OBS offers its picture as NV12, I420 and YUY2. AIR selects the first one, NV12, and then fails to
connect it to its own video display.

## What the extension does

Windows loads the OBS camera into the AIR process as a COM object. `install()` replaces that object's
`IAMStreamConfig::SetFormat` function with one that asks for YUY2 whenever AIR asks for NV12.

Only the memory of the running app changes. The OBS files, the registry and other cameras are not touched.

## Use

Add the extension to the application descriptor:

```xml
<extensions>
	<extensionID>me.whohacked.ane.ObsCameraFix</extensionID>
</extensions>
```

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
| `protected` | Windows refused the change |
| `notSupported` | The extension could not be loaded |

## Known problem

After the camera is detached from its last `Video` or `NetStream` and attached again, no frames arrive.
Keep it attached to a hidden `Video` to avoid this.

## Build

Needs Visual Studio Build Tools (C++ compiler and Windows SDK), Java, and a Flex SDK combined with the AIR SDK.

```powershell
.\build.ps1 -Sdk C:\path\to\sdk
```

The result is `bin\ObsCameraFix.ane`. `bin\unpacked` is for `adl -extdir`.
