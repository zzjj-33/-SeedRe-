param([Parameter(Mandatory=$true)][string]$Out)
# Capture editable source/docs, including untracked files; never stage or commit.
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$outPath = if ([IO.Path]::IsPathRooted($Out)) { [IO.Path]::GetFullPath($Out) }
           else { [IO.Path]::GetFullPath((Join-Path $root $Out)) }
$evidence = Join-Path $root 'temp\evidence\'
if (-not $outPath.StartsWith($evidence, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Snapshot must stay in project temp/evidence'
}
function Assert-NoProjectReparse([string]$Path) {
    $current = [IO.Path]::GetFullPath($Path)
    while ($current -eq $root -or $current.StartsWith($root+'\', [StringComparison]::OrdinalIgnoreCase)) {
        if (Test-Path -LiteralPath $current) {
            if ((Get-Item -LiteralPath $current -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw ('Refusing project reparse path: '+$current)
            }
        }
        if ($current -eq $root) { break }
        $current = [IO.Path]::GetDirectoryName($current)
    }
}
Assert-NoProjectReparse $outPath
if (Test-Path -LiteralPath $outPath) { throw 'Refusing to overwrite a snapshot' }
# The new baseline may be a plain working copy without .git.  Keep the
# snapshot tool usable there: use git when a HEAD exists, otherwise enumerate
# the same editable roots directly.  Never stage or commit.
$git = Get-Command git -ErrorAction SilentlyContinue
$hasGit = ($git -and (Test-Path -LiteralPath (Join-Path $root '.git')))
$head = $null
if ($hasGit) {
    $head = & git -C $root rev-parse HEAD 2>$null
}
if ($hasGit -and $LASTEXITCODE -eq 0 -and $head) {
    $status = @(& git -C $root -c core.quotepath=false status --short)
    $paths = @(& git -C $root -c core.quotepath=false ls-files --cached --others --exclude-standard -- src tests .agents tools docs bootfiles .github skin lang resources third_party/lzma-sdk AGENTS.md Makefile PLAN.md CHANGELOG.md README.md LICENSE THIRD_PARTY_LICENSES.txt)
    if ($LASTEXITCODE -ne 0) { throw 'Cannot list workspace files' }
} else {
    $head = '(no-git)'
    $status = @()
    $scanRoots = @('src','tests','.agents','tools','docs','bootfiles','.github','skin','lang','resources','third_party/lzma-sdk')
    $scanFiles = @('AGENTS.md','Makefile','PLAN.md','CHANGELOG.md','README.md','README.en.md','PRODUCT.md','WIZARD.md','build-wizard.ps1','SOURCE-PACKAGE-README.txt','LICENSE','THIRD_PARTY_LICENSES.txt')
    $found = New-Object System.Collections.Generic.List[string]
    foreach ($rel in $scanRoots) {
        $dir = Join-Path $root $rel
        if (-not (Test-Path -LiteralPath $dir -PathType Container)) { continue }
        foreach ($f in Get-ChildItem -LiteralPath $dir -Recurse -File -Force) {
            $full = [IO.Path]::GetFullPath($f.FullName)
            if (-not $full.StartsWith($root+'\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Path escaped workspace' }
            $found.Add($full.Substring($root.Length + 1).Replace('\','/'))
        }
    }
    foreach ($rel in $scanFiles) {
        if (Test-Path -LiteralPath (Join-Path $root $rel) -PathType Leaf) { $found.Add($rel) }
    }
    $paths = @($found | Sort-Object -Unique)
}
$paths = @($paths | Sort-Object -Unique | Where-Object {
    $_ -notmatch '(^|/)(temp|dl|media|crash-out|__pycache__|old-bcd-snapshots)/' -and
    ($_ -notmatch '^tools/vmtest/' -or $_ -match '^tools/vmtest/[^/]+\.(py|ps1|sh)$') -and
    ($_ -eq 'Makefile' -or $_ -eq 'LICENSE' -or $_ -match '\.(cpp|c|h|py|ps1|sh|md|yaml|yml|json|xml|rc|manifest|inc|conf|lang|txt|mk)$') -and
    $_ -notmatch '(^|/)tmp-[^/]+\.' -and
    (Test-Path -LiteralPath (Join-Path $root $_) -PathType Leaf)
})
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($outPath)) | Out-Null
Assert-NoProjectReparse $outPath
$stream = [IO.File]::Open($outPath, [IO.FileMode]::CreateNew)
$zip = New-Object IO.Compression.ZipArchive($stream, [IO.Compression.ZipArchiveMode]::Create)
$records = @()
try {
    foreach ($path in $paths) {
        $full = [IO.Path]::GetFullPath((Join-Path $root $path))
        if (-not $full.StartsWith($root+'\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Path escaped workspace' }
        Assert-NoProjectReparse $full
        $bytes = [IO.File]::ReadAllBytes($full)
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $hash = [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-','') } finally { $sha.Dispose() }
        $entry = $zip.CreateEntry($path.Replace('\','/'))
        $entryStream = $entry.Open()
        try { $entryStream.Write($bytes,0,$bytes.Length) } finally { $entryStream.Dispose() }
        $records += [ordered]@{path=$path; bytes=$bytes.Length; sha256=$hash}
    }
    $manifest = [ordered]@{head=$head; utc=[DateTime]::UtcNow.ToString('o'); status=$status; files=$records; scope='editable project sources/docs; binaries and VM assets excluded'}
    $manifestBytes = [Text.Encoding]::UTF8.GetBytes(($manifest | ConvertTo-Json -Depth 6))
    $entryStream = $zip.CreateEntry('_snapshot.json').Open()
    try { $entryStream.Write($manifestBytes,0,$manifestBytes.Length) } finally { $entryStream.Dispose() }
} finally { $zip.Dispose(); $stream.Dispose() }
# Independently read every entry back and verify size/hash against the manifest.
$readZip = [IO.Compression.ZipFile]::OpenRead($outPath)
try {
    foreach ($record in $records) {
        $entry = $readZip.GetEntry($record.path.Replace('\','/'))
        if (-not $entry -or $entry.Length -ne $record.bytes) { throw 'Snapshot size verification failed' }
        $entryStream = $entry.Open()
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $hash = [BitConverter]::ToString($sha.ComputeHash($entryStream)).Replace('-','') } finally { $sha.Dispose(); $entryStream.Dispose() }
        if ($hash -ne $record.sha256) { throw 'Snapshot hash verification failed' }
    }
} finally { $readZip.Dispose() }
Write-Output ('Snapshot verified: files='+$records.Count+'; path='+$outPath)
