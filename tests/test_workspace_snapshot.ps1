# Read-only source capture plus isolated overwrite/traversal/junction counterexamples.
$ErrorActionPreference = 'Stop'
function Get-FileSha256([string]$Path) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $stream = [System.IO.File]::OpenRead($Path)
        try { $bytes = $sha.ComputeHash($stream) } finally { $stream.Dispose() }
    } finally { $sha.Dispose() }
    return ([System.BitConverter]::ToString($bytes) -replace '-', '')
}

$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$id = [Guid]::NewGuid().ToString('N')
$evidence = Join-Path $root ('temp\evidence\snapshot-tool-test-'+$id)
$protected = Join-Path $root ('temp\scratch\snapshot-tool-test-'+$id)
$junction = Join-Path $evidence 'junction'
$capture = Join-Path $root 'tools\capture-workspace.ps1'
function Must-Reject([string]$Out) {
    $rejected = $false
    try { & $capture -Out $Out | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw ('Snapshot unexpectedly accepted: '+$Out) }
}
try {
    [IO.Directory]::CreateDirectory($evidence) | Out-Null
    [IO.Directory]::CreateDirectory($protected) | Out-Null
    $out = Join-Path $evidence 'ok.zip'
    & $capture -Out $out
    $hash = (Get-FileSha256 $out)
    Must-Reject $out
    if ((Get-FileSha256 $out) -ne $hash) { throw 'Existing snapshot changed' }
    Must-Reject (Join-Path $protected 'escaped.zip')
    & cmd.exe /d /c mklink /J $junction $protected | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Isolated junction creation failed' }
    Must-Reject (Join-Path $junction 'escaped.zip')
    if (@(Get-ChildItem -LiteralPath $protected -Force).Count -ne 0) { throw 'Snapshot followed junction' }
    Write-Output 'test_workspace_snapshot: PASS (read-back/overwrite/outside-root/ancestor-junction)'
} finally {
    # Delete only the junction itself, then verified unique test directories.
    if (Test-Path -LiteralPath $junction) { [IO.Directory]::Delete($junction) }
    foreach ($path in @($evidence,$protected)) {
        $absolute = [IO.Path]::GetFullPath($path)
        if (-not $absolute.StartsWith($root+'\temp\', [StringComparison]::OrdinalIgnoreCase) -or
            [IO.Path]::GetFileName($absolute) -ne ('snapshot-tool-test-'+$id)) { throw 'Unsafe test cleanup path' }
        if (Test-Path -LiteralPath $absolute) { Remove-Item -LiteralPath $absolute -Recurse -Force }
    }
}
