<#
Shared helpers for the Windows content-setup scripts (setup_*.ps1). Dot-sourced
by each. Downloads are git-free (GitHub codeload zip archives) so end-user Windows
machines need no git; every step is best-effort and returns $false on failure so
the caller can degrade to the GM fallback instead of aborting.
#>
$ErrorActionPreference = 'Continue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

# Windows PowerShell 5.1's Invoke-WebRequest is 10-50x slower on large files while its
# progress bar is active (rendering progress to the installer's hidden console is
# pathological) — the #1 cause of the installer "hanging" on the 1-2 GB content step.
# Silence it globally here so any IWR/Expand-Archive fallback runs at full speed.
$ProgressPreference = 'SilentlyContinue'

# Repo/install root = parent of scripts\ (this file lives in scripts\win\).
$script:SonoraRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path

function Sonora-Say($m)  { Write-Host $m }
function Sonora-Warn2($m){ Write-Host "  WARNING: $m" -ForegroundColor Yellow }

# The venv python (for the .dslibrary/.wav SFZ converters); fall back to any python.
function Get-SonoraPython {
    $vpy = Join-Path $script:SonoraRoot 'src\backend\.venv\Scripts\python.exe'
    if (Test-Path $vpy) { return $vpy }
    $p = Get-Command python -ErrorAction SilentlyContinue
    if ($p) { return $p.Source }
    return $null
}

# Download a URL to a file (atomic via .partial). Returns $true on success.
#
# Prefers the built-in curl.exe (System32\curl.exe, present on every Windows 10/11),
# using the SAME -fL flags macOS uses — it follows redirects (e.g. SourceForge mirrors)
# robustly, has no PowerShell progress-bar slowdown, and retries transient failures.
# Falls back to Invoke-WebRequest only if curl.exe is somehow absent. A bounded timeout
# means a dead mirror fails fast instead of stalling the whole install.
function Get-SonoraDownload($url, $dest, $desc) {
    if ($desc) { Sonora-Say "Downloading $desc ..." }
    $partial = "$dest.partial"
    if (Test-Path $partial) { Remove-Item -Force $partial -ErrorAction SilentlyContinue }

    $curl = Join-Path $env:SystemRoot 'System32\curl.exe'
    if (-not (Test-Path $curl)) {
        $cmd = Get-Command curl.exe -ErrorAction SilentlyContinue
        if ($cmd) { $curl = $cmd.Source } else { $curl = $null }
    }

    if ($curl) {
        # -f fail on HTTP errors, -L follow redirects, --retry transient errors,
        # --connect-timeout/--max-time bound stalls (10 min/file), -o atomic .partial.
        & $curl -fL --retry 3 --retry-delay 2 --connect-timeout 30 --max-time 1800 `
                -o $partial $url *> $null
        if ($LASTEXITCODE -eq 0 -and (Test-Path $partial)) {
            Move-Item -Force $partial $dest
            return $true
        }
        Sonora-Warn2 "curl download failed (exit $LASTEXITCODE): $url"
        if (Test-Path $partial) { Remove-Item -Force $partial -ErrorAction SilentlyContinue }
        # fall through to the IWR fallback
    }

    try {
        Invoke-WebRequest -Uri $url -OutFile $partial -UseBasicParsing -TimeoutSec 600
        Move-Item -Force $partial $dest
        return $true
    } catch {
        Sonora-Warn2 "download failed: $url ($($_.Exception.Message))"
        if (Test-Path $partial) { Remove-Item -Force $partial -ErrorAction SilentlyContinue }
        return $false
    }
}

# Download+extract a GitHub repo ref as a zip (equivalent to `git clone --depth 1`).
# $ref may be a branch ('main'/'master'/'SFZ') or a tag. Returns the extracted repo
# root dir path (…\<repo>-<ref>) on success, or $null.
function Get-SonoraGitHubZip($ownerRepo, $ref, $workDir, [switch]$Tag) {
    New-Item -ItemType Directory -Force -Path $workDir | Out-Null
    $kind = if ($Tag) { 'tags' } else { 'heads' }
    $zip  = Join-Path $workDir ("_" + ($ownerRepo -replace '/', '_') + ".zip")
    $url  = "https://codeload.github.com/$ownerRepo/zip/refs/$kind/$ref"
    if (-not (Get-SonoraDownload $url $zip "$ownerRepo@$ref")) {
        # Retry the other common default-branch name for convenience.
        if (-not $Tag -and $ref -eq 'main') {
            return Get-SonoraGitHubZip $ownerRepo 'master' $workDir
        }
        return $null
    }
    $out = Join-Path $workDir ("x_" + ($ownerRepo -replace '/', '_'))
    if (Test-Path $out) { Remove-Item -Recurse -Force $out }
    try {
        Expand-Archive -Path $zip -DestinationPath $out -Force
    } catch {
        Sonora-Warn2 "extract failed for $ownerRepo ($($_.Exception.Message))"
        return $null
    }
    $root = Get-ChildItem -Directory $out | Select-Object -First 1
    if ($root) { return $root.FullName }
    return $null
}

# Copy a directory tree's *contents* into $dest (creating $dest fresh).
function Copy-SonoraTree($srcDir, $dest) {
    if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
    New-Item -ItemType Directory -Force -Path $dest | Out-Null
    Copy-Item -Recurse -Force (Join-Path $srcDir '*') $dest
}
