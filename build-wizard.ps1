# Local build of the task-based SeedRe interface. No release upload or version bump.
[CmdletBinding()]
param(
    [ValidateSet('demo','ui-test','check','all','package','portable')]
    [string]$Target='check',
    [ValidateSet('x64','x86')]
    [string]$Arch='x64',
    [string]$ToolchainParent='',
    [string]$Python='',
    [string]$GitBin='',
    [ValidateRange(1,32)][int]$Jobs=4
)
$ErrorActionPreference='Stop'
$old=@{}
foreach ($key in 'Path','TMP','TEMP','TMPDIR','PYTHONUTF8','PYTHONIOENCODING','PYTHONDONTWRITEBYTECODE','PSModulePath','GIT_CEILING_DIRECTORIES') {
    $old[$key]=[Environment]::GetEnvironmentVariable($key,'Process')
}
Push-Location -LiteralPath $PSScriptRoot
try {
    if ($Target -in 'package','portable' -and $Arch -ne 'x64') {
        throw 'package and portable build both architectures. Use the default -Arch x64.'
    }
    if ($ToolchainParent) {
        $tc64=Join-Path $ToolchainParent 'mingw64'
        $tc32=Join-Path $ToolchainParent 'mingw32'
    } elseif ($env:MINGW32 -and $env:MINGW64) {
        $tc64=$env:MINGW64
        $tc32=$env:MINGW32
    } else {
        $tc64='D:\Prog\ProgIDE\mingw64'
        $tc32='D:\Prog\ProgIDE\mingw32'
    }
    $tc64=(Resolve-Path -LiteralPath $tc64).Path
    $tc32=(Resolve-Path -LiteralPath $tc32).Path
    foreach ($dir in @($tc64,$tc32)) {
        if ($dir -match '[\s&()!%]') { throw "Use a simple toolchain path without spaces or shell metacharacters. See WIZARD.md. Found $dir" }
    }
    $bin64=Join-Path $tc64 'bin'
    $bin32=Join-Path $tc32 'bin'
    $make=Join-Path $bin64 'mingw32-make.exe'
    foreach ($program in @($make,"$bin64\x86_64-w64-mingw32-g++.exe","$bin32\i686-w64-mingw32-g++.exe","$bin64\windres.exe","$bin32\objdump.exe")) {
        if (!(Test-Path -LiteralPath $program -PathType Leaf)) { throw "Missing $program" }
    }
    if (!$Python) {
        if (Get-Command py.exe -ErrorAction SilentlyContinue) {
            $Python=(& py.exe -3 -c 'import sys; print(sys.executable)')
        } else {
            $Python=(Get-Command python.exe).Source
        }
    }
    $Python=(Resolve-Path -LiteralPath $Python).Path
    & $Python -c 'import sys; sys.exit(0 if sys.version_info >= (3,11) else 1)'
    if ($LASTEXITCODE) { throw 'Python 3.11 or later required.' }
    if ((Split-Path $Python -Leaf) -ine 'python.exe') {
        throw 'Please point -Python at the selected Python installation''s python.exe.'
    }
    if (!$GitBin) {
        $gitRoot=Split-Path (Split-Path (Get-Command git.exe).Source)
        $GitBin=Join-Path $gitRoot 'usr\bin'
    }
    if (!(Test-Path -LiteralPath (Join-Path $GitBin 'bash.exe'))) {
        throw 'Install Git for Windows or pass -GitBin with its usr\bin directory.'
    }
    $GitBin=(Resolve-Path -LiteralPath $GitBin).Path
    $env:Path="$(Split-Path $Python);$bin64;$bin32;$GitBin;"+$old['Path']
    if ($Arch -eq 'x86') { $env:Path="$bin32;"+$env:Path }
    $env:PSModulePath="$env:SystemRoot\System32\WindowsPowerShell\v1.0\Modules;$env:ProgramFiles\WindowsPowerShell\Modules"
    $env:GIT_CEILING_DIRECTORIES=Split-Path $PSScriptRoot
    $env:PYTHONUTF8='1'
    $env:PYTHONIOENCODING='utf-8'
    $env:PYTHONDONTWRITEBYTECODE='1'
    $scratch=[IO.Directory]::CreateDirectory((Join-Path $PSScriptRoot 'temp\scratch'))
    $env:TEMP=$scratch.FullName
    $env:TMP=$env:TEMP
    $env:TMPDIR=$env:TEMP
    $null=[IO.Directory]::CreateDirectory((Join-Path $PSScriptRoot 'temp\evidence'))
    $myshell=$env:ComSpec.Replace('\','/')
    $params=@('-f','Makefile',"-j$Jobs","SHELL=$myshell","ARCH=$Arch",
              "MINGW64=$($tc64.Replace('\','/'))","MINGW32=$($tc32.Replace('\','/'))",
              'PYTHON=python.exe','REUSE_RESCUE=1')
    $steps=switch ($Target) {
        'demo'     { 'wizard-demo' }
        'ui-test'  { 'all'; 'wizard-test' }
        'check'    { 'all'; 'payload-gate'; 'check' }
        'package'  { 'package'; 'sha256'; 'dist-check' }
        'portable' { 'portable' }
        'all'      { 'all' }
    }
    if ($Target -eq 'portable') {
        # Never replace a different build under the same local release name.
        $out='temp/evidence/wizard-'+[DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')
        $params+="RELEASE_DIR=$out"
    }
    foreach ($step in $steps) {
        Write-Host "== $Arch $step =="
        & $make @params $step
        if ($LASTEXITCODE -ne 0) { throw "Build failed during $step (make exit $LASTEXITCODE)." }
    }
    if ($Target -eq 'demo') {
        if ($Arch -eq 'x64') { Write-Host 'Demo: build\SeedRe-Demo.exe' }
        else { Write-Host 'Demo: build-x86\SeedRe-Demo.exe' }
    } elseif ($Target -eq 'portable') {
        Write-Host "Local output: dist\SeedRecover-Portable.exe and $out"
    }
} finally {
    foreach ($key in $old.Keys) { [Environment]::SetEnvironmentVariable($key,$old[$key],'Process') }
    Pop-Location
}
