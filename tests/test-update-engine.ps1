#Requires -Version 5.1
# Offline UpdateCrypto + UpdateStaging + GakuUpdater.exe subprocess verification suite.
# Keep ASCII-only so Windows PowerShell 5.1 can read it without a BOM.
[CmdletBinding()]
param([ValidateSet('Debug', 'Release')][string]$Configuration = 'Release')
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'test-common.ps1')

$binary = Get-GakuTestBinary $repo 'update-engine-tests.exe' $Configuration
$updaterExe = if ($Configuration -eq 'Release') {
    Join-Path $repo 'build\GakuUpdater.exe'
} else {
    Join-Path $repo 'build\debug\GakuUpdater.exe'
}
if (-not (Test-Path -LiteralPath $updaterExe -PathType Leaf)) {
    throw "Missing GakuUpdater.exe at $updaterExe. Run build.ps1 -Configuration $Configuration first."
}

$outputDir = Join-Path $repo 'build\update-engine-tests'
New-Item -ItemType Directory -Path $outputDir -Force | Out-Null
$runDir = Join-Path $outputDir ([Guid]::NewGuid().ToString('N'))
$testRoot = Initialize-GakuTestRoot (Join-Path $runDir 'work-root')
$log = Join-Path $runDir 'update-engine-tests.log'

# 1. Core unit + staging + rollback tests
& $binary $testRoot 2>&1 | Tee-Object -FilePath $log
if ($LASTEXITCODE -ne 0) { throw "update-engine-tests failed: $LASTEXITCODE" }

# 2. Node.js sign-release.mjs cross-verification against C++ Ed25519 + FullOutOfProcess apply
$node = Get-Command node -ErrorAction SilentlyContinue
if ($node) {
    $signScript = Join-Path $repo 'tools\sign-release.mjs'
    $keyPath = Join-Path $runDir 'temp-ed25519.pem'
    $keygenOut = & $node.Source $signScript keygen --out-key $keyPath | Out-String
    if ($LASTEXITCODE -ne 0) { throw "sign-release.mjs keygen failed" }
    if ($keygenOut -notmatch 'PUBLIC_KEY_BASE64=([^\r\n]+)') {
        throw "Failed to parse PUBLIC_KEY_BASE64 from sign-release.mjs output"
    }
    $pubB64 = $Matches[1].Trim()

    $releaseDir = Join-Path $runDir 'signed-release'
    New-Item -ItemType Directory -Path (Join-Path $releaseDir 'GakuLoader\tools') -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $releaseDir 'version.dll'), 'signed-loader-v1.2.0', [Text.Encoding]::ASCII)
    [IO.File]::WriteAllText((Join-Path $releaseDir 'WebView2Loader.dll'), 'signed-wv2-v1.2.0', [Text.Encoding]::ASCII)
    [IO.File]::WriteAllText((Join-Path $releaseDir 'GakuLoader\tools\GakuUpdater.exe'), 'signed-updater-v1.2.0', [Text.Encoding]::ASCII)

    & $node.Source $signScript sign --dir $releaseDir --version '1.2.0' --key $keyPath 2>&1 | Tee-Object -FilePath $log -Append
    if ($LASTEXITCODE -ne 0) { throw "sign-release.mjs sign failed" }
    & $node.Source $signScript verify --dir $releaseDir --version '1.2.0' --pubkey $pubB64 2>&1 | Tee-Object -FilePath $log -Append
    if ($LASTEXITCODE -ne 0) { throw "sign-release.mjs verify failed" }

    & $binary --verify-signed-dir $releaseDir '1.2.0' $pubB64 2>&1 | Tee-Object -FilePath $log -Append
    if ($LASTEXITCODE -ne 0) { throw "C++ cross-verification of Node.js signature failed: $LASTEXITCODE" }
}

# 3. Real GakuUpdater.exe subprocess test: wait for child PID + apply plugin + reject unsigned loader
$subGame = Join-Path $runDir 'updater-e2e\game'
$subLocal = Join-Path $subGame 'GakuLoader'
$subPayload = Join-Path $subLocal 'Staging\payloads\tx-sub-plugin'
New-Item -ItemType Directory -Path (Join-Path $subLocal 'plugins') -Force | Out-Null
New-Item -ItemType Directory -Path $subPayload -Force | Out-Null
[IO.File]::WriteAllText((Join-Path $subGame 'version.dll'), 'keep-core-dll', [Text.Encoding]::ASCII)

$pluginBytes = [Text.Encoding]::ASCII.GetBytes('real-updater-plugin-payload')
$pluginPath = Join-Path $subPayload 'SampleSub.dll'
[IO.File]::WriteAllBytes($pluginPath, $pluginBytes)
$pluginSha = (Get-FileHash -LiteralPath $pluginPath -Algorithm SHA256).Hash.ToLowerInvariant()

$subDoc = @{
    schema = 'gakuloader-staging/1'
    operations = @(
        @{
            txId = 'tx-sub-plugin'
            packageId = 'sample.sub'
            kind = 'plugin'
            action = 'install'
            targetVersion = '1.0.0'
            payloadDir = 'tx-sub-plugin'
            requiresCoreUpdater = $false
            files = @(
                @{
                    targetRoot = 'plugins'
                    relativeTargetPath = 'SampleSub.dll'
                    sha256 = $pluginSha
                }
            )
        }
    )
} | ConvertTo-Json -Depth 6
[IO.File]::WriteAllText((Join-Path $subLocal 'Staging\pending-updates.json'), $subDoc, (New-Object Text.UTF8Encoding($false)))

$sleeper = Start-Process -FilePath 'powershell.exe' -ArgumentList '-NoProfile', '-Command', 'Start-Sleep -Milliseconds 350' -WindowStyle Hidden -PassThru
$updaterProc = Start-Process -FilePath $updaterExe -ArgumentList @(
    '--wait-pid', $sleeper.Id.ToString(),
    '--game-root', "`"$subGame`"",
    '--local-root', "`"$subLocal`"",
    '--silent'
) -PassThru -Wait
if ($updaterProc.ExitCode -ne 0) {
    throw "GakuUpdater.exe plugin apply failed with exit code $($updaterProc.ExitCode)"
}
$installedPlugin = Join-Path $subLocal 'plugins\SampleSub.dll'
if (-not (Test-Path -LiteralPath $installedPlugin -PathType Leaf)) {
    throw "GakuUpdater.exe did not install SampleSub.dll"
}
if ([IO.File]::ReadAllText($installedPlugin) -ne 'real-updater-plugin-payload') {
    throw "GakuUpdater.exe installed unexpected SampleSub.dll content"
}

# Negative subprocess check: unsigned loader update must be rejected with exit code 1
$badPayload = Join-Path $subLocal 'Staging\payloads\tx-unsigned-core'
New-Item -ItemType Directory -Path $badPayload -Force | Out-Null
$badCorePath = Join-Path $badPayload 'version.dll'
[IO.File]::WriteAllText($badCorePath, 'rogue-core', [Text.Encoding]::ASCII)
$badCoreSha = (Get-FileHash -LiteralPath $badCorePath -Algorithm SHA256).Hash.ToLowerInvariant()
$badDoc = @{
    schema = 'gakuloader-staging/1'
    operations = @(
        @{
            txId = 'tx-unsigned-core'
            packageId = 'gakuloader.core'
            kind = 'loader'
            action = 'update'
            targetVersion = '9.9.9'
            payloadDir = 'tx-unsigned-core'
            requiresCoreUpdater = $true
            files = @(
                @{
                    targetRoot = 'game-root'
                    relativeTargetPath = 'version.dll'
                    sha256 = $badCoreSha
                }
            )
        }
    )
} | ConvertTo-Json -Depth 6
[IO.File]::WriteAllText((Join-Path $subLocal 'Staging\pending-updates.json'), $badDoc, (New-Object Text.UTF8Encoding($false)))

$updaterReject = Start-Process -FilePath $updaterExe -ArgumentList @(
    '--game-root', "`"$subGame`"",
    '--local-root', "`"$subLocal`"",
    '--silent'
) -PassThru -Wait
if ($updaterReject.ExitCode -eq 0) {
    throw "GakuUpdater.exe unexpectedly accepted an unsigned loader transaction!"
}
if ([IO.File]::ReadAllText((Join-Path $subGame 'version.dll')) -ne 'keep-core-dll') {
    throw "GakuUpdater.exe modified version.dll despite rejecting unsigned transaction!"
}

$report = [ordered]@{
    suite = 'update-engine'
    result = 'PASS'
    configuration = $Configuration
    completedUtc = [DateTime]::UtcNow.ToString('o')
    root = $testRoot
    output = $log
    executable = $binary
    executableSha256 = Get-GakuFileHash $binary
    updaterExe = $updaterExe
    updaterSha256 = Get-GakuFileHash $updaterExe
    scope = 'Offline SHA-256, RFC 8032 Ed25519, staging transactions, rollback, and GakuUpdater.exe subprocess checks.'
}
$report | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $outputDir 'report.json') -Encoding UTF8
Write-Output 'PASS: update-engine suite (crypto, staging, rollback, and GakuUpdater.exe subprocess checks).'
