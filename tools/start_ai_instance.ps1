# Starts an isolated second Minecraft Bedrock instance with redirected Roaming/Local
# AppData and foreground-steal protection (ported from NEL's NelAiInstance, MIT License).
#
#   ./tools/start_ai_instance.ps1 [-Root C:\bedrock-mcp-ai\instance1] [-BinDir build\relwithdebinfo]
#                                 [-TimeoutSeconds 60]
#
# Order matters: start your primary Minecraft instance first. While a secondary instance
# runs, the standard launcher refuses to start another copy of the same package.
# Both instances sign in with the PC's Xbox account: do not join the same server from both.
[CmdletBinding()]
param(
    [string]$Root = 'C:\bedrock-mcp-ai\instance1',
    [string]$BinDir,
    [string]$PackageFamilyName = 'Microsoft.MinecraftUWP_8wekyb3d8bbwe',
    [int]$TimeoutSeconds = 60
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot
if (-not $BinDir) { $BinDir = Join-Path $repo 'build\relwithdebinfo' }

$launcher = Join-Path $BinDir 'bedrock_mcp_instance_launch.exe'
$redirect = Join-Path $BinDir 'bedrock_mcp_instance_redirect.dll'
foreach ($f in $launcher, $redirect) {
    if (-not (Test-Path $f)) {
        throw "missing $f (configure with -DBEDROCK_MCP_BUILD_MULTI_INSTANCE=ON and build first)"
    }
}
if ($Root -match '\\AppData\\') {
    throw 'Root must be outside AppData (package file virtualization applies there)'
}

$sw = [Diagnostics.Stopwatch]::StartNew()
New-Item -ItemType Directory -Force $Root | Out-Null
$log = Join-Path $Root 'launch.log'
Remove-Item $log -ErrorAction SilentlyContinue

Invoke-CommandInDesktopPackage -PackageFamilyName $PackageFamilyName -AppId 'Game' `
    -Command $launcher -Args "--root $Root --dll $redirect"

$aiPid = $null
while (-not $aiPid) {
    if ($sw.Elapsed.TotalSeconds -gt $TimeoutSeconds) {
        throw "bedrock_mcp_instance_launch did not report READY within ${TimeoutSeconds}s (see $log)"
    }
    Start-Sleep -Milliseconds 300
    if (Test-Path $log) {
        $text = Get-Content $log -Raw
        if ($text -match 'FAILED: (.*)') { throw "bedrock_mcp_instance_launch: $($Matches[1])" }
        if ($text -match 'READY pid (\d+)') { $aiPid = [int]$Matches[1] }
    }
}

Write-Output ("READY isolated pid {0}; data {1}; elapsed {2} ms" -f $aiPid, $Root, $sw.ElapsedMilliseconds)
