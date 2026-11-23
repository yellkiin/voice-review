param([string]$Destination=(Join-Path $PSScriptRoot '../.deps'), [switch]$WithSources)
$ErrorActionPreference='Stop'
$dir=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
[void][IO.Directory]::CreateDirectory($dir)
$mirror='https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/'
function Get-VerifiedArchive([string]$Url,[string]$Name,[string]$Hash,[string]$Algorithm='SHA1') {
    $file=Join-Path $dir $Name
    if ((Test-Path -LiteralPath $file) -and (Get-FileHash -LiteralPath $file -Algorithm $Algorithm).Hash -eq $Hash) { return $file }
    $partial=$file+'.'+[Guid]::NewGuid().ToString('N')+'.tmp'
    try {
        & curl.exe --fail --location --silent --show-error --retry 2 --connect-timeout 20 --max-time 1200 $Url --output $partial
        if ($LASTEXITCODE -or (Get-FileHash -LiteralPath $partial -Algorithm $Algorithm).Hash -ne $Hash) { throw "下载或摘要校验失败：$Name" }
        if ([IO.File]::Exists($file)) { [IO.File]::Replace($partial,$file,[Management.Automation.Language.NullString]::Value) }
        else { [IO.File]::Move($partial,$file) }
    } finally { if ([IO.File]::Exists($partial)) { [IO.File]::Delete($partial) } }
    return $file
}
$qt='6.8.1-0-202411221531qtbase-Windows-Windows_10_22H2-Mingw-Windows-Windows_10_22H2-X86_64.7z'
$gcc='13.1.0-202407240918mingw1310.7z'
$ninja='1.12.1-202502251256ninja_win64.7z'
$cmake='3.30.5-202502251255windows64_x64_cmake_tools.7z'
$settings=@(
    @(('qt6_681/qt6_681/qt.qt6.681.win64_mingw/'+$qt),$qt,'9bd59293eea334a214bc2e8997b140846a8448c5','bin/Qt6Core.dll','.'),
    @(('tools_mingw1310/qt.tools.win64_mingw1310/'+$gcc),$gcc,'23c4bdecc1a2d2588f1b32b3e6cbf64d2a7ee852','Tools/mingw1310_64/bin/g++.exe','.'),
    @(('tools_ninja/qt.tools.ninja/'+$ninja),$ninja,'540f19f3c38ce7e8b7b54b9283bac2165e30dee7','ninja.exe','.'),
    @(('tools_cmake/qt.tools.cmake/'+$cmake),'cmake-3.30.5.7z','5ad8e1765b801c1c57cd3f03c0293534e8fced57','cmake/bin/ctest.exe','cmake'))
foreach ($spec in $settings) {
    if ([IO.File]::Exists((Join-Path $dir $spec[3]))) { continue }
    $archive=Get-VerifiedArchive ($mirror+$spec[0]) $spec[1] $spec[2]
    $out=Join-Path $dir $spec[4]
    [void][IO.Directory]::CreateDirectory($out)
    & tar.exe -xf $archive -C $out
    if ($LASTEXITCODE -or ![IO.File]::Exists((Join-Path $dir $spec[3]))) { throw ('解压失败：'+$spec[1]) }
}
if ($WithSources) {
    $name='qtbase-everywhere-src-6.8.1.tar.xz'
    [void](Get-VerifiedArchive ('https://download.qt.io/archive/qt/6.8/6.8.1/submodules/'+$name) $name '40b14562ef3bd779bc0e0418ea2ae08fa28235f8ea6e8c0cb3bce1d6ad58dcaf' 'SHA256')
}
Write-Output $dir
