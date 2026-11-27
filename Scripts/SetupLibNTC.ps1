<#
.SYNOPSIS
    Assembles NVIDIA RTX NTC SDK (LibNTC) files into Plugins/NTC/ThirdParty/LibNTC/.

.DESCRIPTION
    NVIDIA RTX SDKs License prohibits redistributing LibNTC headers or binaries in this repository.
    After downloading the official RTXNTC release ZIP and RTXNTC-Library headers from NVIDIA-RTX/RTXNTC,
    run this script to:
      1. Copy libntc.dll into Plugins/NTC/ThirdParty/LibNTC/bin/Win64/
      2. Copy include/libntc/ into Plugins/NTC/ThirdParty/LibNTC/include/libntc/
      3. Generate the MSVC import library libntc.lib via dumpbin /exports + lib /def
      4. Refresh NTC.Build.cs timestamp so UBT detects NTC_WITH_LIBNTC=1 on the next build.

.PARAMETER SdkZipOrDir
    Path to the official NVIDIA release ZIP (e.g. RTXNTC_windows_x64_v0.10.1b.zip)
    or an extracted directory containing libntc.dll.

.PARAMETER HeadersDir
    Path to the RTXNTC-Library repository root, its include/ directory, or include/libntc/ directory
    (must contain ntc.h).

.PARAMETER PluginRoot
    Optional path to the NTC plugin folder. Defaults to <RepoRoot>/Plugins/NTC
    (or the parent directory if this script is placed inside a packaged plugin).

.EXAMPLE
    .\Scripts\SetupLibNTC.ps1 -SdkZipOrDir D:\Downloads\RTXNTC_windows_x64_v0.10.1b.zip -HeadersDir D:\Src\RTXNTC-Library
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$SdkZipOrDir,

    [Parameter(Mandatory = $true)]
    [string]$HeadersDir,

    [string]$PluginRoot = ""
)

$ErrorActionPreference = "Stop"

function Resolve-PluginRoot {
    param([string]$ExplicitRoot)
    if ($ExplicitRoot) {
        $resolved = (Resolve-Path $ExplicitRoot).Path
        if (-not (Test-Path (Join-Path $resolved "NTC.uplugin"))) {
            throw "NTC.uplugin not found under PluginRoot: $resolved"
        }
        return $resolved
    }
    $scriptDir = Split-Path -Parent $PSCommandPath
    $candidates = @(
        (Join-Path (Split-Path -Parent $scriptDir) "Plugins\NTC"),
        (Split-Path -Parent $scriptDir),
        $scriptDir
    )
    foreach ($dir in $candidates) {
        if (Test-Path (Join-Path $dir "NTC.uplugin")) {
            return (Resolve-Path $dir).Path
        }
    }
    throw "Could not locate NTC.uplugin automatically. Pass -PluginRoot explicitly."
}

function Find-MsvcTool {
    param([string]$ToolName)
    $inPath = Get-Command $ToolName -ErrorAction SilentlyContinue
    if ($inPath) {
        return $inPath.Source
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($installPath) {
            $vcToolsRoot = Join-Path $installPath "VC\Tools\MSVC"
            if (Test-Path $vcToolsRoot) {
                $tool = Get-ChildItem -Path $vcToolsRoot -Filter $ToolName -Recurse -ErrorAction SilentlyContinue |
                    Where-Object { $_.FullName -match 'Hostx64\\x64\\' } |
                    Sort-Object FullName -Descending |
                    Select-Object -First 1
                if ($tool) {
                    return $tool.FullName
                }
            }
        }
    }
    throw "Could not find $ToolName. Run from a Visual Studio x64 Developer Prompt or install MSVC C++ x64 build tools."
}

function Resolve-HeaderSource {
    param([string]$BaseDir)
    $resolved = (Resolve-Path $BaseDir).Path
    $candidates = @(
        $resolved,
        (Join-Path $resolved "libntc"),
        (Join-Path $resolved "include\libntc")
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $c "ntc.h")) {
            return $c
        }
    }
    throw "Could not find ntc.h under '$resolved' (checked root, libntc/, and include/libntc/)."
}

$pluginDir = Resolve-PluginRoot -ExplicitRoot $PluginRoot
$thirdPartyDir = Join-Path $pluginDir "ThirdParty\LibNTC"
$binDir = Join-Path $thirdPartyDir "bin\Win64"
$libDir = Join-Path $thirdPartyDir "lib\Win64"
$incDir = Join-Path $thirdPartyDir "include\libntc"

$headerSrc = Resolve-HeaderSource -BaseDir $HeadersDir
$dumpbinExe = Find-MsvcTool -ToolName "dumpbin.exe"
$libExe = Find-MsvcTool -ToolName "lib.exe"

Write-Host "[NTC] Plugin root : $pluginDir"
Write-Host "[NTC] Headers src : $headerSrc"
Write-Host "[NTC] dumpbin.exe : $dumpbinExe"
Write-Host "[NTC] lib.exe     : $libExe"

$tempDir = Join-Path ([System.IO.Path]::GetTempPath()) ("ntc_sdk_setup_" + [System.Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $tempDir -Force | Out-Null

try {
    $resolvedSdk = (Resolve-Path $SdkZipOrDir).Path
    $dllSource = $null
    if (Test-Path $resolvedSdk -PathType Container) {
        $dllMatch = Get-ChildItem -Path $resolvedSdk -Filter "libntc.dll" -Recurse | Select-Object -First 1
        if ($dllMatch) { $dllSource = $dllMatch.FullName }
    } elseif ($resolvedSdk -match '\.zip$') {
        Write-Host "[NTC] Extracting $resolvedSdk ..."
        Expand-Archive -Path $resolvedSdk -DestinationPath $tempDir -Force
        $dllMatch = Get-ChildItem -Path $tempDir -Filter "libntc.dll" -Recurse | Select-Object -First 1
        if ($dllMatch) { $dllSource = $dllMatch.FullName }
    } elseif ([System.IO.Path]::GetFileName($resolvedSdk) -ieq "libntc.dll") {
        $dllSource = $resolvedSdk
    }

    if (-not $dllSource) {
        throw "Could not find libntc.dll inside '$resolvedSdk'."
    }

    New-Item -ItemType Directory -Path $binDir -Force | Out-Null
    New-Item -ItemType Directory -Path $libDir -Force | Out-Null
    if (Test-Path $incDir) {
        Remove-Item -Path $incDir -Recurse -Force
    }
    New-Item -ItemType Directory -Path $incDir -Force | Out-Null

    $dllDest = Join-Path $binDir "libntc.dll"
    Copy-Item -Path $dllSource -Destination $dllDest -Force
    Copy-Item -Path (Join-Path $headerSrc "*") -Destination $incDir -Recurse -Force

    Write-Host "[NTC] Generating libntc.lib from libntc.dll exports ..."
    $exportsText = & $dumpbinExe /nologo /exports $dllDest
    if ($LASTEXITCODE -ne 0) {
        throw "dumpbin /exports failed with exit code $LASTEXITCODE"
    }

    $symbols = New-Object System.Collections.Generic.List[string]
    foreach ($line in $exportsText) {
        # Match lines like: "  1  0 00012340 ntcCreateContext"
        if ($line -match '^\s*\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+(\S+)') {
            $sym = $Matches[1]
            if ($sym -and $sym -ne "[NONAME]") {
                $symbols.Add($sym)
            }
        }
    }
    if ($symbols.Count -eq 0) {
        throw "No exported symbols found in $dllDest."
    }

    $defPath = Join-Path $tempDir "libntc.def"
    $defLines = @("LIBRARY libntc", "EXPORTS") + ($symbols | ForEach-Object { "    $_" })
    Set-Content -Path $defPath -Value $defLines -Encoding ASCII

    $libDest = Join-Path $libDir "libntc.lib"
    & $libExe /nologo "/def:$defPath" /machine:x64 "/out:$libDest" | Out-Null
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $libDest)) {
        throw "lib.exe failed to generate $libDest (exit code $LASTEXITCODE)."
    }

    # Touch NTC.Build.cs so UBT invalidates cached makefile and switches NTC_WITH_LIBNTC=1
    $buildCs = Join-Path $pluginDir "Source\NTC\NTC.Build.cs"
    if (Test-Path $buildCs) {
        (Get-Item $buildCs).LastWriteTime = Get-Date
    }

    Write-Host ""
    Write-Host "[NTC] LibNTC SDK assembled successfully!" -ForegroundColor Green
    Write-Host "  DLL     : $dllDest ($([Math]::Round((Get-Item $dllDest).Length / 1MB, 2)) MB)"
    Write-Host "  LIB     : $libDest ($($symbols.Count) exported symbols)"
    Write-Host "  Headers : $incDir"
    Write-Host "  Touched : $buildCs (UBT will rebuild with NTC_WITH_LIBNTC=1)"
}
finally {
    if (Test-Path $tempDir) {
        Remove-Item -Path $tempDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
