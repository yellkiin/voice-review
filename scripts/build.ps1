param(
    [string]$QtRoot=(Join-Path $PSScriptRoot '../.deps'),
    [string]$BuildDir=(Join-Path $PSScriptRoot '../build/qt-release'),
    [switch]$StoreOnly
)
$ErrorActionPreference='Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..')).TrimEnd('\')
$QtRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($QtRoot)
$BuildDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDir)
if (!(Test-Path -LiteralPath (Join-Path $QtRoot 'Tools/mingw1310_64/bin/g++.exe')) -or
    !(Test-Path -LiteralPath (Join-Path $QtRoot 'ninja.exe')) -or
    !(Test-Path -LiteralPath (Join-Path $QtRoot 'cmake/bin/ctest.exe')) -or
    !(Test-Path -LiteralPath (Join-Path $QtRoot 'bin/Qt6Core.dll'))) { & "$PSScriptRoot/bootstrap-qt.ps1" -Destination $QtRoot }
$drives = [Collections.Generic.List[string]]::new()
function Mount-BuildRoot([string]$Path) {
    if ($Path -notmatch '[^\x00-\x7f]') { return $Path }
    foreach ($letter in 'R','V','W','X','Y','Z','U','T','S') {
        $drive = $letter + ':'
        if ([IO.Directory]::Exists($drive+'\')) { continue }
        & subst.exe $drive $Path
        if ($LASTEXITCODE -eq 0) {
            $drives.Add($drive)
            return $drive+'\'
        }
    }
    throw '无法分配临时构建盘符。请使用 ASCII 路径或空出一个盘符后重试。'
}
function Map-WorkingPath([string]$Path, [string]$Alias) {
    $prefix = $root+'\'
    if ($Path.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase)) {
        $inside = Join-Path $Alias $Path.Substring($prefix.Length)
        if ($inside -notmatch '[^\x00-\x7f]') { return $inside }
    }
    return Mount-BuildRoot $Path
}
$oldPath = $env:Path
$oldPlugins = $env:QT_PLUGIN_PATH
if (!$StoreOnly) { & "$PSScriptRoot/bootstrap-pdfium.ps1" -Destination (Join-Path $QtRoot 'pdfium') }
try {
    [void][IO.Directory]::CreateDirectory($BuildDir)
    $source = Mount-BuildRoot $root
    $sdk = Map-WorkingPath $QtRoot $source
    $build = Map-WorkingPath $BuildDir $source
    $output=$build
    if ($build.TrimEnd('\') -eq [IO.Path]::GetPathRoot($build).TrimEnd('\')) {
        # Ninja's default "all" alias is incorrect if its build tree is a drive root.
        $build=Join-Path $build 'cmake-work'
    }
    $compiler = Join-Path $sdk 'Tools/mingw1310_64/bin/g++.exe'
    $ninja = Join-Path $sdk 'ninja.exe'
    $env:Path=(Split-Path $compiler)+';'+(Join-Path $sdk 'bin')+';'+$oldPath
    $env:QT_PLUGIN_PATH=Join-Path $sdk 'plugins'
    $cmake = Join-Path $sdk 'cmake/bin/cmake.exe'
    if (![IO.File]::Exists($cmake)) {
        $installed = Get-Command cmake.exe -ErrorAction SilentlyContinue
        if ($installed) { $cmake = $installed.Source }
        else { throw '请先运行 scripts/bootstrap-qt.ps1，安装 CMake。' }
    }
    $cache=[IO.Path]::Combine($build,'CMakeCache.txt')
    $argsList = @('-S',$source,'-B',$build,'-G','Ninja',
        "-DCMAKE_MAKE_PROGRAM:FILEPATH=$ninja","-DCMAKE_CXX_COMPILER:FILEPATH=$compiler",
        "-DCMAKE_PREFIX_PATH=$sdk","-DPDFIUM_ROOT=$sdk/pdfium","-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$output",'-DCMAKE_CXX_FLAGS=-no-canonical-prefixes',
        '-DCMAKE_BUILD_TYPE=Release',('-DVOICE_REVIEW_STORE_ONLY=' + $(if ($StoreOnly) {'ON'} else {'OFF'})))
    if ([IO.File]::Exists($cache)) {
        $cacheText=[IO.File]::ReadAllText($cache)
        $expected=$source.Replace('\','/').TrimEnd('/')
        $previous=[regex]::Match($cacheText,'(?m)^CMAKE_HOME_DIRECTORY:INTERNAL=(.+)$').Groups[1].Value.Trim().TrimEnd('/')
        $oldBuild=[regex]::Match($cacheText,'(?m)^CMAKE_CACHEFILE_DIR:INTERNAL=(.+)$').Groups[1].Value.Trim().TrimEnd('/')
        if (($previous -and $previous -ine $expected) -or ($oldBuild -and $oldBuild -ine $build.Replace('\','/').TrimEnd('/'))) {
            $argsList=@('--fresh')+$argsList
        }
    }
    & $cmake @argsList
    if ($LASTEXITCODE) { throw "CMake 配置失败，退出码 $LASTEXITCODE。" }
    & $cmake --build $build --parallel 4
    if ($LASTEXITCODE) { throw "编译失败，退出码 $LASTEXITCODE。" }
    & (Join-Path (Split-Path $cmake) 'ctest.exe') --test-dir $build --output-on-failure
    if ($LASTEXITCODE) { throw "测试失败，退出码 $LASTEXITCODE。" }
    Write-Output "Build: $BuildDir"
} finally {
    $env:Path=$oldPath
    $env:QT_PLUGIN_PATH=$oldPlugins
    foreach ($drive in $drives) { & subst.exe $drive /D }
}
