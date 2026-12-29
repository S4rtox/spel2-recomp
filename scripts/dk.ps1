# Windows PowerShell wrapper for spel2-recomp Docker Compose services.
# Compatible with Windows PowerShell 5.1 and PowerShell 7+.
#
# Usage:
#   .\scripts\dk.ps1 build [service...]
#   .\scripts\dk.ps1 <dev|ghidra|android> <command...>

$ErrorActionPreference = "Stop"

function Show-Usage {
    [Console]::Error.WriteLine("Usage: .\scripts\dk.ps1 <dev|ghidra|android> <command...>")
    [Console]::Error.WriteLine("       .\scripts\dk.ps1 build [service...]")
    exit 2
}

if ($args.Count -lt 1) {
    Show-Usage
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path

New-Item -ItemType Directory -Force -Path (Join-Path $RepoRoot ".empty_input") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $RepoRoot ".empty_fmod") | Out-Null

if ([string]::IsNullOrEmpty($env:HOST_UID)) {
    $env:HOST_UID = "1000"
}
if ([string]::IsNullOrEmpty($env:HOST_GID)) {
    $env:HOST_GID = "1000"
}

$ComposeFile = Join-Path $RepoRoot "docker\compose.yaml"
$ComposeArgs = @("compose", "--project-directory", $RepoRoot, "-f", $ComposeFile)

$First = [string]$args[0]
$Rest = @()
if ($args.Count -gt 1) {
    $Rest = $args[1..($args.Count - 1)]
}

if ($First -eq "build") {
    & docker @ComposeArgs build @Rest
    exit $LASTEXITCODE
}

if (@("dev", "ghidra", "android") -notcontains $First) {
    [Console]::Error.WriteLine("Unknown service: $First")
    Show-Usage
}

if ($Rest.Count -lt 1) {
    Show-Usage
}

$RunArgs = @("run", "--rm")
if ([Console]::IsInputRedirected) {
    $RunArgs += "-T"
}
$RunArgs += $First
$RunArgs += $Rest

& docker @ComposeArgs @RunArgs
exit $LASTEXITCODE
