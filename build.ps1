# Builds bin\ObsCameraFix.ane (32-bit and 64-bit Windows), and bin\unpacked, which adl loads.
# Needs Visual Studio Build Tools with the C++ compiler and a Windows SDK, Java, and a Flex SDK
# combined with the AIR SDK:
#
#   .\build.ps1 -Sdk C:\path\to\sdk
#
# Without -Sdk, the environment variable AIR_HOME is used.
param([string]$Sdk = $env:AIR_HOME)
$ErrorActionPreference = 'Stop'

if (-not $Sdk -or -not (Test-Path "$Sdk\include\FlashRuntimeExtensions.h")) { throw 'Give the folder of the AIR SDK with -Sdk, or in AIR_HOME.' }

$here = $PSScriptRoot
$out = "$here\bin"
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -products * -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'The C++ compiler was not found.' }

function Invoke-Native([string]$What, [scriptblock]$Command) {
	& $Command
	if ($LASTEXITCODE -ne 0) { throw "$What failed, exit code $LASTEXITCODE" }
}

foreach ($arch in @(@('x86', 'win'), @('x64', 'win64'))) {
	$dir = "$out\$($arch[0])"
	New-Item -ItemType Directory -Force $dir | Out-Null
	# /MT: users do not need the Visual C++ runtime installed. 0x0A00: only allow what Windows 10 has
	$cl = "cl /nologo /std:c++17 /O2 /W4 /WX /EHsc /MT /LD /utf-8 /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A000000 /I`"$Sdk\include`" `"$here\native\ObsCameraFix.cpp`" /Fo`"$dir\\`" /Fe`"$dir\ObsCameraFix.dll`" /link /DYNAMICBASE /NXCOMPAT `"$Sdk\lib\$($arch[1])\FlashRuntimeExtensions.lib`" strmiids.lib ole32.lib`r`n@if errorlevel 1 exit /b 1`r`n@dumpbin /nologo /dependents /headers `"$dir\ObsCameraFix.dll`" >`"$dir\dumpbin.txt`""
	$bat = "$dir\compile.cmd"
	Set-Content $bat "@set PATH=%PATH%;${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer`r`n@call `"$vs\VC\Auxiliary\Build\vcvarsall.bat`" $($arch[0]) >nul`r`n@$cl" -Encoding ascii
	Invoke-Native "C++ build $($arch[0])" { cmd /c $bat }

	# only DLLs that every Windows 10 has, and AIR itself, may be needed
	$needs = Select-String -Path "$dir\dumpbin.txt" -Pattern '^\s+(\S.*\.dll)\s*$' | ForEach-Object { $_.Matches[0].Groups[1].Value }
	$other = $needs | Where-Object { $_ -notin 'KERNEL32.dll', 'ole32.dll', 'Adobe AIR.dll' }
	if (-not $needs -or $other) { throw "Unexpected DLLs needed by the $($arch[0]) version: $other" }
	"$($arch[0]) needs: $($needs -join ', ')"
}

# an app cannot use an extension with a newer SWF version than its own, so this one is kept low
Invoke-Native 'compc' { java -jar "$Sdk\lib\compc.jar" "+flexlib=$Sdk\frameworks" +configname=air "-source-path=$here\as3" '-include-classes=me.whohacked.ane.ObsCameraFix' -swf-version=14 "-output=$out\ObsCameraFix.swc" }

# each platform folder gets the library.swf from the swc
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead("$out\ObsCameraFix.swc")
try {
	$swf = $zip.GetEntry('library.swf')
	foreach ($a in 'x86', 'x64') { [IO.Compression.ZipFileExtensions]::ExtractToFile($swf, "$out\$a\library.swf", $true) }
} finally { $zip.Dispose() }

Invoke-Native 'adt' { java -jar "$Sdk\lib\adt.jar" -package -target ane "$out\ObsCameraFix.ane" "$here\extension.xml" -swc "$out\ObsCameraFix.swc" -platform Windows-x86 -C "$out\x86" library.swf ObsCameraFix.dll -platform Windows-x86-64 -C "$out\x64" library.swf ObsCameraFix.dll }

# adl loads extensions from a folder that holds the unpacked .ane, named like the .ane
$unpacked = "$out\unpacked\ObsCameraFix.ane"
if (Test-Path $unpacked) { Remove-Item -Recurse -Force $unpacked }
New-Item -ItemType Directory -Force $unpacked | Out-Null
[IO.Compression.ZipFile]::ExtractToDirectory("$out\ObsCameraFix.ane", $unpacked)

Get-Item "$out\ObsCameraFix.ane" | Select-Object Name, Length
