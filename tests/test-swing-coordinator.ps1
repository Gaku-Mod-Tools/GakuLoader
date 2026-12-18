#Requires -Version 5.1
# SwingCoordinator test suite: exercises real MinHook swing-physics dispatch and swing-policy arbitration.
#
# NOTE: Keep this script ASCII-only (PowerShell 5.1 reads BOM-less files as ANSI).
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release'
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'test-common.ps1')

$testRoot = Initialize-GakuTestRoot (Join-Path $repo 'build\swing-coordinator-tests')
$pluginDir = Join-Path $testRoot 'GakuLoader\plugins'
$fixtureDir = Join-Path $repo "build\tests\$Configuration\paths-fixtures"
Assert-GakuPluginDir $fixtureDir @('paths-alpha.dll', 'paths-beta.dll', 'paths-uppercase.dll') | Out-Null
New-Item -ItemType Directory -Force -Path $pluginDir | Out-Null
foreach ($dll in @('paths-alpha.dll', 'paths-beta.dll', 'paths-uppercase.dll')) {
    Copy-Item -LiteralPath (Join-Path $fixtureDir $dll) -Destination (Join-Path $pluginDir $dll) -Force
}

$cAbi = Get-GakuTestBinary $repo 'c-abi-test.exe' $Configuration
& $cAbi
if ($LASTEXITCODE -ne 0) { throw "c-abi-test.exe failed with exit code $LASTEXITCODE" }

$exe = Get-GakuTestBinary $repo 'swing-coordinator-tests.exe' $Configuration
& $exe $testRoot
if ($LASTEXITCODE -ne 0) { throw "swing-coordinator-tests.exe failed with exit code $LASTEXITCODE" }

$report = [ordered]@{
    suite = 'swing-coordinator'
    result = 'PASS'
    configuration = $Configuration
    completedUtc = [DateTime]::UtcNow.ToString('o')
    executable = $exe
    executableSha256 = Get-GakuFileHash $exe
}
$report | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $testRoot 'report.json') -Encoding UTF8
exit 0
