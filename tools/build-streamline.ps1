<#
.SYNOPSIS
    Incrementally build the Streamline fork plugins staged by Community Shaders.

.PARAMETER Config
    MSBuild configuration. Defaults to Develop.

.PARAMETER Required
    Fail instead of reusing stale output or skipping when build prerequisites
    are unavailable. Shipping and CI-parity builds enable this switch.
#>
[CmdletBinding()]
param(
    [string]$Config = 'Develop',
    [switch]$Required
)

$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot  = Split-Path -Parent $ScriptDir
$SlSrc     = Join-Path $RepoRoot 'extern\Streamline'
$Artifacts = Join-Path $SlSrc '_artifacts'
$ProjDir   = Join-Path $SlSrc '_project\vs2022'
$Sln       = Join-Path $ProjDir 'streamline.sln'

# Keep this list aligned with the top-level CMake staging filter.
$plugins = @('sl.interposer', 'sl.fsr', 'sl.fsr_g', 'sl.xess')

function Get-PluginDll([string]$name) { Join-Path $Artifacts "$name\${Config}_x64\$name.dll" }

function Stop-Build([string]$Message) { Write-Error "[build-streamline] $Message"; exit 1 }
function Stop-IfRequired([string]$Message) { if ($Required) { Stop-Build $Message } }

# Initialize Streamline on a cold checkout.
if (-not (Test-Path (Join-Path $SlSrc 'premake.lua'))) {
    Write-Host "[build-streamline] initializing extern/Streamline submodule..."
    # PowerShell 5.1 treats Git progress on stderr as a terminating error.
    $prevEAP = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    & git -C $RepoRoot submodule update --init -- extern/Streamline 2>&1 | Write-Host
    $ErrorActionPreference = $prevEAP
}
if (-not (Test-Path (Join-Path $SlSrc 'premake.lua'))) {
    Stop-IfRequired "extern/Streamline is required but could not be initialized"
    Write-Warning "[build-streamline] extern/Streamline still not checked out after submodule init. Skipping optional Streamline build; use -Required for packaging/CI."
    exit 0
}

# Initialize the nested FFX and XeSS headers used by the fork plugins.
$ffxInc  = Join-Path $SlSrc 'external\fidelityfx-sdk\ffx-api\include'
$xessInc = Join-Path $SlSrc 'external\xess\inc'
if ((-not (Test-Path $ffxInc)) -or (-not (Test-Path $xessInc))) {
    Write-Host "[build-streamline] initializing Streamline nested submodules (FFX / XeSS headers)..."
    $prev = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    & git -C $SlSrc submodule update --init -- external/fidelityfx-sdk external/xess 2>&1 | Write-Host
    $ErrorActionPreference = $prev
    $missingHeaders = @()
    if (-not (Test-Path $ffxInc))  { $missingHeaders += $ffxInc }
    if (-not (Test-Path $xessInc)) { $missingHeaders += $xessInc }
    if ($missingHeaders.Count -ne 0) {
        Stop-IfRequired "required dependency headers are missing: $($missingHeaders -join ', ')"
        Write-Warning "[build-streamline] dependency headers are missing: $($missingHeaders -join ', ')"
    }
}

# Dirty tracked sources bypass the commit-based incremental skip.
$sha = ''
try { $sha = (& git -C $SlSrc rev-parse HEAD 2>$null) } catch {}
if ($LASTEXITCODE -ne 0 -or -not $sha) {
    Stop-IfRequired "could not resolve the extern/Streamline revision"
    $sha = 'unknown'
}
$short = $sha.Substring(0, [Math]::Min(8, $sha.Length))
$statusOutput = $null
try { $statusOutput = (& git -C $SlSrc status --porcelain --untracked-files=no 2>$null) } catch {}
if ($LASTEXITCODE -ne 0) {
    Stop-IfRequired "could not verify the extern/Streamline working tree"
    $dirty = $true
} else {
    $dirty = [bool]$statusOutput
}
$Stamp = Join-Path $Artifacts ".cs-sl-sha-$Config"

$dlls     = $plugins | ForEach-Object { Get-PluginDll $_ }
$haveDlls = ($dlls | ForEach-Object { Test-Path $_ }) -notcontains $false

if (-not $dirty -and $haveDlls -and (Test-Path $Stamp) -and ((Get-Content $Stamp -Raw).Trim() -eq $sha)) {
    Write-Host "[build-streamline] fork plugins up to date ($short) - skipping"
    exit 0
}

# Locate MSBuild before CMake initializes the compiler environment.
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$msbuild = $null
if (Test-Path $vswhere) {
    foreach ($folder in 'Bin\amd64', 'Bin') {
        if (-not $msbuild) {
            $msbuild = (& $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find "MSBuild\**\$folder\MSBuild.exe" 2>$null | Select-Object -First 1)
        }
    }
}
if (-not $msbuild -or -not (Test-Path $msbuild)) {
    if ($haveDlls) {
        Stop-IfRequired "MSBuild is required to verify the Streamline fork build at $short"
        Write-Warning "[build-streamline] MSBuild not found; reusing the existing fork plugins (they may be stale vs $short)."
        exit 0
    }
    Stop-IfRequired "MSBuild is required and no fork plugins are available; install Visual Studio with the C++ workload"
    Write-Warning "[build-streamline] MSBuild not found and no fork plugins present. Skipping optional Streamline build; use -Required for packaging/CI. Install Visual Studio 2022+ with the C++ workload."
    exit 0
}

# Generate the project tree only when it is missing.
if (-not (Test-Path $Sln)) {
    Write-Host "[build-streamline] generating VS solution (setup.bat: packman + premake)..."
    # setup.bat requires the Streamline root as cmd's working directory.
    $prevEAP = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    & cmd /c "cd /d $SlSrc && .\setup.bat vs2022" 2>&1 | Write-Host
    $ErrorActionPreference = $prevEAP
    if (-not (Test-Path $Sln)) { Stop-Build "setup.bat did not produce $Sln" }
}

# No stamp while the DLLs are being replaced, so a build that fails part-way is never taken for a finished one.
if (Test-Path $Stamp) { Remove-Item $Stamp -Force }

Write-Host "[build-streamline] building fork plugins [$($plugins -join ', ')] ($short, ${Config}_x64)..."

# Build projects directly because the generated solution rejects plugin target names.
foreach ($p in $plugins) {
    $vcxproj = Join-Path $ProjDir "$p.vcxproj"
    if (-not (Test-Path $vcxproj)) { Stop-Build "missing project $vcxproj" }
    & $msbuild $vcxproj /m /p:Configuration=$Config /p:Platform=x64 /v:minimal /nologo
    if ($LASTEXITCODE -ne 0) { Stop-Build "msbuild failed for $p" }
}

$missing = $plugins | Where-Object { -not (Test-Path (Get-PluginDll $_)) }
if ($missing) {
    Stop-Build "build reported success but missing: $($missing -join ', ')"
}

# A dirty build matches no commit: its stamp keeps the next clean build from being skipped.
$stampValue = if ($dirty) { "$sha-dirty" } else { $sha }
Set-Content -Path $Stamp -Value $stampValue -Encoding ascii
Write-Host "[build-streamline] done ($short)"
exit 0
