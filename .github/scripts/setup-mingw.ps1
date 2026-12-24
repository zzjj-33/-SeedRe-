# CI only: both architectures are needed even by x64 check's x86 portable bootstrap.
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or -not $env:RUNNER_TEMP -or -not $env:GITHUB_ENV -or -not $env:GITHUB_PATH) {
    throw 'CI setup only; local builds must use D:\Prog\ProgIDE toolchains'
}
$release = '14.2.0-rt_v12-rev0'
$seven = (Get-Command 7z.exe -ErrorAction SilentlyContinue).Source
if (-not $seven) { $seven = 'C:\Program Files\7-Zip\7z.exe' }
if (-not (Test-Path -LiteralPath $seven -PathType Leaf)) { throw '7-Zip is required by CI setup' }
$configs = @(
    @{Name='MINGW64'; Triple='x86_64-w64-mingw32'; Archive='x86_64-14.2.0-release-posix-seh-ucrt-rt_v12-rev0.7z'},
    @{Name='MINGW32'; Triple='i686-w64-mingw32'; Archive='i686-14.2.0-release-posix-dwarf-ucrt-rt_v12-rev0.7z'}
)
foreach ($config in $configs) {
    $directory = Join-Path $env:RUNNER_TEMP ('sysrecover-'+$config.Name)
    New-Item -ItemType Directory -Path $directory -Force | Out-Null
    $archive = Join-Path $directory $config.Archive
    Invoke-WebRequest -Uri ('https://github.com/niXman/mingw-builds-binaries/releases/download/'+$release+'/'+$config.Archive) -OutFile $archive
    & $seven x $archive ('-o'+$directory) -y | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Toolchain extraction failed' }
    $compilers = @(Get-ChildItem -LiteralPath $directory -Recurse -Filter ($config.Triple+'-g++.exe'))
    if ($compilers.Count -ne 1) { throw 'Compiler mapping must be unique' }
    $compiler = $compilers[0]
    $version = & $compiler.FullName -dumpfullversion
    if ($LASTEXITCODE -ne 0 -or $version -ne '14.2.0') { throw 'CI compiler version mismatch' }
    $triple = & $compiler.FullName -dumpmachine
    if ($LASTEXITCODE -ne 0 -or $triple -ne $config.Triple) { throw 'CI compiler architecture mismatch' }
    $toolRoot = $compiler.Directory.Parent.FullName
    ($config.Name+'='+$toolRoot) | Out-File -FilePath $env:GITHUB_ENV -Append -Encoding utf8
    $compiler.Directory.FullName | Out-File -FilePath $env:GITHUB_PATH -Append -Encoding utf8
    if ($config.Name -eq 'MINGW64' -and -not (Test-Path -LiteralPath (Join-Path $compiler.Directory.FullName 'mingw32-make.exe'))) {
        throw 'Pinned toolchain is missing make'
    }
}
