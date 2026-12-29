<#
.SYNOPSIS
    Incrementally build the staged DXVK d3d11 and dxgi DLLs.

.PARAMETER BuildType
    Meson build type. Defaults to release.

.PARAMETER Required
    Fail instead of reusing stale output or skipping when build prerequisites
    are unavailable. Shipping and CI-parity builds enable this switch.
#>
[CmdletBinding()]
param(
    [string]$BuildType = 'release',
    [switch]$Required
)

$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot  = Split-Path -Parent $ScriptDir
$DxvkSrc   = Join-Path $RepoRoot 'extern\dxvk'
$BuildDir  = Join-Path $DxvkSrc 'build'
$D3d11Dll  = Join-Path $BuildDir 'src\d3d11\dxvk_d3d11.dll'
$DxgiDll   = Join-Path $BuildDir 'src\dxgi\dxvk_dxgi.dll'
$Stamp     = Join-Path $BuildDir '.cs-dxvk-sha'

function Stop-Build([string]$Message) { Write-Error "[build-dxvk] $Message"; exit 1 }
function Stop-IfRequired([string]$Message) { if ($Required) { Stop-Build $Message } }

# Initialize the submodule and required nested projects on a cold checkout.
$vulkanHdr = Join-Path $DxvkSrc 'include\vulkan\include\vulkan\vulkan.h'
if ((-not (Test-Path (Join-Path $DxvkSrc 'meson.build'))) -or (-not (Test-Path $vulkanHdr))) {
    Write-Host "[build-dxvk] initializing extern/dxvk submodule (+ nested Vulkan/SPIRV headers)..."
    # PowerShell 5.1 treats Git progress on stderr as a terminating error.
    $prevEAP = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'
        & git -C $RepoRoot submodule update --init --recursive -- extern/dxvk 2>&1 | Write-Host
    } finally {
        $ErrorActionPreference = $prevEAP
    }
}
$missingSources = @()
if (-not (Test-Path (Join-Path $DxvkSrc 'meson.build'))) { $missingSources += 'meson.build' }
if (-not (Test-Path $vulkanHdr)) { $missingSources += 'nested Vulkan headers' }
if ($missingSources.Count -ne 0) {
    $missingDescription = $missingSources -join ', '
    Stop-IfRequired "extern/dxvk is required but initialization is incomplete ($missingDescription)"
    Write-Warning "[build-dxvk] extern/dxvk initialization is incomplete ($missingDescription). Skipping optional DXVK build; use -Required for packaging/CI."
    exit 0
}

$sha = ''
try { $sha = (& git -C $DxvkSrc rev-parse HEAD 2>$null) } catch {}
if ($LASTEXITCODE -ne 0 -or -not $sha) {
    Stop-IfRequired "could not resolve the extern/dxvk revision"
    $sha = 'unknown'
}
$short = $sha.Substring(0, [Math]::Min(8, $sha.Length))
$statusOutput = $null
try { $statusOutput = (& git -C $DxvkSrc status --porcelain --untracked-files=no --ignore-submodules=none 2>$null) } catch {}
if ($LASTEXITCODE -ne 0) {
    Stop-IfRequired "could not verify the extern/dxvk working tree"
    $dirty = $true
    $stampReusable = $false
} else {
    $dirty = [bool]$statusOutput
    $stampReusable = $true

    # The diff only says that a nested submodule is dirty, not how, so the stamp can't cover it.
    if (@($statusOutput | Where-Object { $_ -cmatch '^.m\s' }).Count -ne 0) {
        Stop-IfRequired "a nested DXVK submodule has uncommitted changes"
        $stampReusable = $false
    }
}

$diffHash = 'clean'
if ($dirty) {
    $diffHash = ''
    $diffFile = Join-Path ([System.IO.Path]::GetTempPath()) ("cs-dxvk-diff-{0}.patch" -f [guid]::NewGuid())
    try {
        & git -C $DxvkSrc diff --no-ext-diff --binary --ignore-submodules=none --submodule=diff "--output=$diffFile" HEAD
        if ($LASTEXITCODE -eq 0) {
            $diffHash = (& git -C $DxvkSrc hash-object $diffFile 2>$null)
            if ($LASTEXITCODE -ne 0) { $diffHash = '' }
        }
    } catch {
        $diffHash = ''
    } finally {
        Remove-Item -LiteralPath $diffFile -Force -ErrorAction SilentlyContinue
    }
    if (-not $diffHash) {
        Stop-IfRequired "could not fingerprint the extern/dxvk changes"
        $diffHash = 'unavailable'
        $stampReusable = $false
    }
}

$haveDlls = (Test-Path $D3d11Dll) -and (Test-Path $DxgiDll)
$buildKey = "$sha-$diffHash|$BuildType|b_ndebug=true|cpp_args=/arch:AVX|apis=d3d11,dxgi"

if ($stampReusable -and $haveDlls -and (Test-Path $Stamp) -and ((Get-Content $Stamp -Raw).Trim() -eq $buildKey)) {
    Write-Host "[build-dxvk] DXVK d3d11+dxgi up to date ($short) - skipping"
    exit 0
}

$meson = (Get-Command meson -ErrorAction SilentlyContinue).Source
if (-not $meson) {
    $python = (Get-Command python -ErrorAction SilentlyContinue).Source
    if ($python) {
        $pythonScripts = (& $python -c "import sysconfig; print(sysconfig.get_path('scripts'))" 2>$null)
        if ($LASTEXITCODE -eq 0 -and $pythonScripts -and (Test-Path $pythonScripts)) {
            $env:Path = "$pythonScripts;$env:Path"
            $meson = (Get-Command meson -ErrorAction SilentlyContinue).Source
        }
    }
}
if (-not $meson) {
    if ($haveDlls) {
        Stop-IfRequired "meson is required to verify the DXVK build at $short; install it with 'python -m pip install meson ninja'"
        Write-Warning "[build-dxvk] meson not found; reusing the existing DXVK build (it may be stale vs $short)."
        exit 0
    }
    Stop-IfRequired "meson is required and no DXVK build is available; install it with 'python -m pip install meson ninja'"
    Write-Warning "[build-dxvk] meson not found and no DXVK build present. Skipping optional DXVK build; use -Required for packaging/CI. Install it with 'pip install meson ninja'."
    exit 0
}

Write-Host "[build-dxvk] building DXVK d3d11+dxgi ($short, $BuildType)..."

# No stamp while the DLLs are being replaced, so a build that fails part-way is never taken for a finished one.
if (Test-Path $Stamp) { Remove-Item $Stamp -Force }

$options = '--buildtype', $BuildType, '-Db_ndebug=true', '-Dcpp_args=/arch:AVX', '-Denable_d3d8=false', '-Denable_d3d9=false', '-Denable_d3d10=false'
# Meson compile reconfigures existing builds and Ninja handles source changes incrementally.
if (-not (Test-Path (Join-Path $BuildDir 'build.ninja'))) {
    & $meson setup $BuildDir $DxvkSrc --vsenv @options
    if ($LASTEXITCODE -ne 0) { Stop-Build "meson setup failed" }
}

# Reapply the requested build type and fixed project flags to existing build directories.
& $meson configure $BuildDir @options
if ($LASTEXITCODE -ne 0) { Stop-Build "meson configure ($BuildType, ndebug, /arch:AVX, d3d11+dxgi only) failed" }

& $meson compile -C $BuildDir
if ($LASTEXITCODE -ne 0) { Stop-Build "meson compile failed" }

if (-not ((Test-Path $D3d11Dll) -and (Test-Path $DxgiDll))) {
    Stop-Build "build reported success but dxvk_d3d11.dll/dxvk_dxgi.dll are missing"
}

Set-Content -Path $Stamp -Value $buildKey -Encoding ascii
Write-Host "[build-dxvk] done ($short)"
exit 0
