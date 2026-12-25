# Starts an isolated second Minecraft Bedrock instance with redirected Roaming/Local
# AppData and foreground-steal protection (ported from NEL's NelAiInstance, MIT License).
#
#   ./tools/start_ai_instance.ps1 [-Instance 1] [-Root C:\bedrock-mcp-ai\instance1] [-Port 18083]
#                                 [-BinDir build\relwithdebinfo] [-NoInject] [-NoCopy] [-TimeoutSeconds 60]
#
# -Instance 1 to 9 picks the default root and port (18083 for 1, 18084 for 2, ...), so several run
# side by side: 1..3 | ForEach-Object { ./tools/start_ai_instance.ps1 -Instance $_ }
# Then call the relay's tools with "instance", or connect to http://127.0.0.1:<Port>/mcp.
# -NoCopy loads the payload from -BinDir itself. A shell inside a packaged app (the Claude desktop
# app) needs it, because the game cannot see that app's private copy in LOCALAPPDATA.
#
# Order matters: start your primary Minecraft instance first. While a secondary instance
# runs, the standard launcher refuses to start another copy of the same package.
# All instances use the PC's Xbox account: do not join the same server from two of them.
[CmdletBinding()]
param(
    [ValidateRange(1, 9)][int]$Instance = 1,
    [string]$Root,
    [string]$BinDir,
    [string]$PackageFamilyName = 'Microsoft.MinecraftUWP_8wekyb3d8bbwe',
    [ValidateRange(0, 65535)][int]$Port = 0,
    [switch]$NoInject,
    [switch]$NoCopy,
    [int]$TimeoutSeconds = 60
)
$ErrorActionPreference = 'Stop'
if (-not $Root) { $Root = "C:\bedrock-mcp-ai\instance$Instance" }
if (-not $Port) { $Port = 18082 + $Instance }
$repo = Split-Path $PSScriptRoot

function Test-Port {
    $client = New-Object Net.Sockets.TcpClient
    try { $client.Connect('127.0.0.1', $Port); $true } catch { $false } finally { $client.Dispose() }
}
if (-not $BinDir) {
    # Next to this script in a release folder, else the build output.
    $inRelease = Test-Path (Join-Path $PSScriptRoot 'bedrock_mcp_instance_launch.exe')
    $BinDir = if ($inRelease) { $PSScriptRoot } else { Join-Path $repo 'build\relwithdebinfo' }
}
# The launcher runs with another working directory and quotes end at \", so pass full paths
# without a trailing backslash.
$BinDir = (Resolve-Path -LiteralPath $BinDir).ProviderPath
$Root = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Root).TrimEnd('\')

$launcher = Join-Path $BinDir 'bedrock_mcp_instance_launch.exe'
$redirect = Join-Path $BinDir 'bedrock_mcp_instance_redirect.dll'
$injector = Join-Path $BinDir 'bedrock_mcp_injector.exe'
foreach ($f in @($launcher, $redirect) + @(if (-not $NoInject) { $injector })) {
    if (-not (Test-Path $f)) {
        throw "missing $f (build the project first, or pass -BinDir)"
    }
}
if ("$Root\" -match '\\AppData\\') {
    throw 'Root must be outside AppData (package file virtualization applies there)'
}
New-Item -ItemType Directory -Force $Root | Out-Null

# start.lock is held while this script runs, instance.lock by the game itself (redirect.cpp), so
# two games never share a data folder, even when started at the same moment.
function Lock-File($name) {
    try { [IO.File]::Open((Join-Path $Root $name), 'OpenOrCreate', 'ReadWrite', 'None') }
    catch [IO.IOException] { $null }
}
$startLock = Lock-File 'start.lock'
if (-not $startLock) { throw "another start_ai_instance.ps1 is starting a game in $Root" }
try {
    $gameLock = Lock-File 'instance.lock'
    if (-not $gameLock) { throw "a game is already running in $Root" }
    $gameLock.Dispose()
    if (Test-Port) { throw "port $Port is in use; this instance may be running already, or pass another -Instance or -Port" }

    $sw = [Diagnostics.Stopwatch]::StartNew()
    $log = Join-Path $Root 'launch.log'
    Remove-Item $log -ErrorAction SilentlyContinue

    Invoke-CommandInDesktopPackage -PackageFamilyName $PackageFamilyName -AppId 'Game' `
        -Command $launcher -Args "--root `"$Root`" --dll `"$redirect`" --port $Port"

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

    if (-not $NoInject) {
        # The same grace the relay gives a starting game before it injects.
        Start-Sleep -Seconds 8
        $injectArgs = @('--pid', $aiPid)
        if ($NoCopy) { $injectArgs += '--no-copy' }
        & $injector @injectArgs
        if ($LASTEXITCODE -ne 0) { throw "could not inject the MCP payload into pid $aiPid" }
        $deadline = (Get-Date).AddSeconds(30)
        while (-not (Test-Port)) {
            if ((Get-Date) -gt $deadline) { throw "the MCP payload in pid $aiPid does not listen on port $Port" }
            Start-Sleep -Milliseconds 500
        }
        Write-Output "MCP: http://127.0.0.1:$Port/mcp"
    }
}
finally {
    $startLock.Dispose()
}
