# Starts an isolated second Minecraft Bedrock instance with redirected Roaming/Local
# AppData and foreground-steal protection (ported from NEL's NelAiInstance, MIT License).
#
#   ./tools/start_ai_instance.ps1 [-Root C:\bedrock-mcp-ai\instance1] [-BinDir build\relwithdebinfo]
#                                 [-Port 18083] [-NoInject] [-TimeoutSeconds 60]
#
# Then connect an MCP client to http://127.0.0.1:<Port>/mcp. The relay serves only the primary game.
#
# Order matters: start your primary Minecraft instance first. While a secondary instance
# runs, the standard launcher refuses to start another copy of the same package.
# Both instances sign in with the PC's Xbox account: do not join the same server from both.
[CmdletBinding()]
param(
    [string]$Root = 'C:\bedrock-mcp-ai\instance1',
    [string]$BinDir,
    [string]$PackageFamilyName = 'Microsoft.MinecraftUWP_8wekyb3d8bbwe',
    [ValidateRange(1, 65535)][int]$Port = 18083,
    [switch]$NoInject,
    [int]$TimeoutSeconds = 60
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot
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

$sw = [Diagnostics.Stopwatch]::StartNew()
New-Item -ItemType Directory -Force $Root | Out-Null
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
    & $injector --pid $aiPid
    if ($LASTEXITCODE -ne 0) { throw "could not inject the MCP payload into pid $aiPid" }
    $deadline = (Get-Date).AddSeconds(30)
    while ($true) {
        $client = New-Object Net.Sockets.TcpClient
        try { $client.Connect('127.0.0.1', $Port); break }
        catch {
            if ((Get-Date) -gt $deadline) {
                throw "the MCP payload in pid $aiPid does not listen on port $Port (is it in use?)"
            }
            Start-Sleep -Milliseconds 500
        }
        finally { $client.Dispose() }
    }
    Write-Output "MCP: http://127.0.0.1:$Port/mcp"
}
