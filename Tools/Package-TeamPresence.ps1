<#
.SYNOPSIS
  Builds TeamPresence as a standalone, project-independent plugin package and zips it.

.EXAMPLE
  .\Tools\Package-TeamPresence.ps1
  .\Tools\Package-TeamPresence.ps1 -EngineDir "D:\UE_5.8" -OutDir D:\Dist
#>
param(
	[string]$EngineDir = "C:\Program Files\Epic Games\UE_5.8",
	[string]$OutDir = (Join-Path $PSScriptRoot "..\Dist")
)

$ErrorActionPreference = "Stop"
$plugin = (Resolve-Path (Join-Path $PSScriptRoot "..\Plugins\TeamPresence\TeamPresence.uplugin")).Path
$uat = Join-Path $EngineDir "Engine\Build\BatchFiles\RunUAT.bat"
if (-not (Test-Path $uat)) { throw "RunUAT.bat not found: $uat (use -EngineDir)" }

New-Item -ItemType Directory -Force $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path
$pkg = Join-Path $OutDir "TeamPresence"
if (Test-Path $pkg) { Remove-Item -Recurse -Force $pkg }

& $uat BuildPlugin "-Plugin=$plugin" "-Package=$pkg" -TargetPlatforms=Win64 -Rocket
if ($LASTEXITCODE -ne 0) { throw "BuildPlugin failed ($LASTEXITCODE)" }

# Drop build junk and the 65 MB pdb; add the README. Firebase settings live in the host project, not here.
Remove-Item -Recurse -Force (Join-Path $pkg "Intermediate") -ErrorAction SilentlyContinue
Remove-Item -Force (Join-Path $pkg "Binaries\Win64\*.pdb") -ErrorAction SilentlyContinue
Copy-Item (Join-Path (Split-Path $plugin) "README.md") $pkg

$engineVer = (Get-Content (Join-Path $EngineDir "Engine\Build\Build.version") -Raw | ConvertFrom-Json)
$zip = Join-Path $OutDir ("TeamPresence-UE{0}.{1}.zip" -f $engineVer.MajorVersion, $engineVer.MinorVersion)
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path $pkg -DestinationPath $zip
Write-Host "Package: $zip"
