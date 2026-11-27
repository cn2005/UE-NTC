<#
.SYNOPSIS
    Packages a clean, license-compliant NTC source plugin ZIP for GitHub Releases.

.DESCRIPTION
    Creates dist/NTC-UE5.8-v<Version>.zip containing ONLY:
      - NTC/NTC.uplugin
      - NTC/README.md
      - NTC/Resources/
      - NTC/Source/
      - NTC/ThirdParty/LibNTC/README.md  (NO NVIDIA binaries, .lib, or headers!)
      - NTC/Scripts/SetupLibNTC.ps1
      - NTC/LICENSE
      - NTC/NOTICE.md
      - NTC/LICENSES/NVIDIA-RTX-SDKs.txt

    Strictly excludes Binaries/, Intermediate/, Saved/, and any NVIDIA SDK binaries/headers
    to comply with the NVIDIA RTX SDKs License.

.EXAMPLE
    .\Scripts\PackPluginRelease.ps1
#>
[CmdletBinding()]
param(
    [string]$Version = "",
    [string]$OutDir = ""
)

$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent (Split-Path -Parent $PSCommandPath)
$pluginSrc = Join-Path $repoRoot "Plugins\NTC"
$upluginPath = Join-Path $pluginSrc "NTC.uplugin"

if (-not (Test-Path $upluginPath)) {
    throw "NTC.uplugin not found at $upluginPath"
}

if (-not $Version) {
    $uplugin = Get-Content -Path $upluginPath -Raw | ConvertFrom-Json
    $Version = $uplugin.VersionName
}
if (-not $OutDir) {
    $OutDir = Join-Path $repoRoot "dist"
}

New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$stageRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("ntc_release_" + [System.Guid]::NewGuid().ToString("N"))
$stagePlugin = Join-Path $stageRoot "NTC"
New-Item -ItemType Directory -Path $stagePlugin -Force | Out-Null

try {
    Copy-Item -Path $upluginPath -Destination $stagePlugin
    Copy-Item -Path (Join-Path $pluginSrc "README.md") -Destination $stagePlugin
    Copy-Item -Path (Join-Path $pluginSrc "Source") -Destination (Join-Path $stagePlugin "Source") -Recurse
    if (Test-Path (Join-Path $pluginSrc "Resources")) {
        Copy-Item -Path (Join-Path $pluginSrc "Resources") -Destination (Join-Path $stagePlugin "Resources") -Recurse
    }

    # ThirdParty placeholder README only (NEVER copy NVIDIA DLL/LIB/headers)
    $tpDest = Join-Path $stagePlugin "ThirdParty\LibNTC"
    New-Item -ItemType Directory -Path $tpDest -Force | Out-Null
    Copy-Item -Path (Join-Path $pluginSrc "ThirdParty\LibNTC\README.md") -Destination $tpDest

    # Include SDK setup helper inside the packaged plugin
    $scriptsDest = Join-Path $stagePlugin "Scripts"
    New-Item -ItemType Directory -Path $scriptsDest -Force | Out-Null
    Copy-Item -Path (Join-Path $repoRoot "Scripts\SetupLibNTC.ps1") -Destination $scriptsDest

    # Include license and third-party notices inside NTC/ so extracting over a project never overwrites project root files
    Copy-Item -Path (Join-Path $repoRoot "LICENSE") -Destination $stagePlugin
    Copy-Item -Path (Join-Path $repoRoot "NOTICE.md") -Destination $stagePlugin
    $licensesDest = Join-Path $stagePlugin "LICENSES"
    New-Item -ItemType Directory -Path $licensesDest -Force | Out-Null
    Copy-Item -Path (Join-Path $repoRoot "LICENSES\NVIDIA-RTX-SDKs.txt") -Destination $licensesDest

    # Safety audit: abort if any forbidden NVIDIA SDK files slipped in
    $forbidden = Get-ChildItem -Path $stagePlugin -Recurse -File | Where-Object {
        $_.Extension -in @(".dll", ".lib", ".pdb", ".exp", ".exe", ".zip") -or
        $_.FullName -match 'ThirdParty\\LibNTC\\include\\'
    }
    if ($forbidden) {
        $list = ($forbidden | ForEach-Object { $_.FullName }) -join "`n  "
        throw "Refusing to package forbidden binary/SDK files:`n  $list"
    }

    $zipPath = Join-Path $OutDir ("NTC-UE5.8-v{0}.zip" -f $Version)
    if (Test-Path $zipPath) {
        Remove-Item -Path $zipPath -Force
    }
    Compress-Archive -Path $stagePlugin -DestinationPath $zipPath -CompressionLevel Optimal

    $sizeKB = [Math]::Round((Get-Item $zipPath).Length / 1KB, 1)
    Write-Host "[NTC] Release archive created: $zipPath ($sizeKB KB)" -ForegroundColor Green
}
finally {
    if (Test-Path $stageRoot) {
        Remove-Item -Path $stageRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
