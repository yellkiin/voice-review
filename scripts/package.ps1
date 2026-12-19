param(
    [string]$QtRoot=(Join-Path $PSScriptRoot '../.deps'),
    [string]$BuildDir=(Join-Path $PSScriptRoot '../build/qt-release'),
    [string]$Destination=(Join-Path $PSScriptRoot '../dist'),
    [string]$Name='VoiceReview-Windows-x64'
)
$ErrorActionPreference='Stop'
if ($Name -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]{0,90}$') { throw '打包名称只能使用英文字母、数字、点、连字符和下划线。' }
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$QtRoot=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($QtRoot)
$BuildDir=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDir)
$Destination=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
[void][IO.Directory]::CreateDirectory($Destination)
$final=Join-Path $Destination $Name
if ((Test-Path -LiteralPath $final) -or (Test-Path -LiteralPath ($final+'.zip')) -or (Test-Path -LiteralPath ($final+'.zip.sha256'))) { throw '同名成品已存在。请另选 -Name 或 -Destination。' }
& "$PSScriptRoot/bootstrap-qt.ps1" -Destination $QtRoot -WithSources
& "$PSScriptRoot/build.ps1" -QtRoot $QtRoot -BuildDir $BuildDir
$stage=Join-Path $Destination ('.package-'+[Guid]::NewGuid().ToString('N'))
$portable=Join-Path $stage $Name
[void][IO.Directory]::CreateDirectory($portable)
function Copy-PackageFile([string]$Source,[string]$Relative) {
    $target=Join-Path $portable $Relative
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
    [IO.File]::Copy($Source,$target)
}
try {
    Copy-PackageFile (Join-Path $BuildDir 'VoiceReview.exe') 'VoiceReview.exe'
    Copy-PackageFile (Join-Path $BuildDir 'pdfium.dll') 'pdfium.dll'
    foreach ($file in 'LICENSE','VERSION') {
        Copy-PackageFile (Join-Path $QtRoot ('pdfium/'+$file)) ('third-party/pdfium/'+$file)
    }
    Copy-Item -LiteralPath (Join-Path $QtRoot 'pdfium/licenses') -Destination (Join-Path $portable 'third-party/pdfium/licenses') -Recurse
    foreach ($module in 'Core','Gui','Widgets','Sql') {
        $dll="Qt6$module.dll"
        Copy-PackageFile (Join-Path $QtRoot ('bin/'+$dll)) $dll
    }
    foreach ($dll in 'libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll') {
        Copy-PackageFile (Join-Path $QtRoot ('Tools/mingw1310_64/bin/'+$dll)) $dll
    }
    foreach ($plugin in 'platforms/qwindows.dll','sqldrivers/qsqlite.dll','styles/qmodernwindowsstyle.dll') {
        Copy-PackageFile (Join-Path $QtRoot ('plugins/'+$plugin)) ('plugins/'+$plugin)
    }
    [IO.File]::WriteAllLines((Join-Path $portable 'qt.conf'),[string[]]@('[Paths]','Prefix=.','Plugins=plugins'))
    Copy-PackageFile (Join-Path $root 'scripts/review-tools.ps1') 'scripts/review-tools.ps1'
    Copy-PackageFile (Join-Path $root 'scripts/install-app.ps1') 'scripts/install-app.ps1'
    Copy-PackageFile (Join-Path $root 'scripts/install-editor.ps1') 'scripts/install-editor.ps1'
    foreach ($verb in 'Install','Uninstall') {
        $lines=@('@echo off','setlocal',('powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\install-app.ps1" -Action '+$verb),
                 'set "voiceReviewSetupExit=%errorlevel%"','if not "%voiceReviewSetupExit%"=="0" pause','exit /b %voiceReviewSetupExit%')
        [IO.File]::WriteAllLines((Join-Path $portable ($verb.ToLowerInvariant()+'.cmd')),[string[]]$lines)
    }
    [void][IO.Directory]::CreateDirectory((Join-Path $portable 'src'))
    Copy-Item -LiteralPath (Join-Path $root 'src/services') -Destination (Join-Path $portable 'src/services') -Recurse
    Copy-Item -LiteralPath (Join-Path $root 'bridges') -Destination (Join-Path $portable 'bridges') -Recurse
    Copy-PackageFile (Join-Path $root 'README.md') 'README.md'
    if ([IO.File]::Exists((Join-Path $root 'LICENSE'))) {
        Copy-PackageFile (Join-Path $root 'LICENSE') 'LICENSE'
    }
    foreach ($doc in 'docs/user/快速上手.md','docs/user/使用教程.md','docs/host-acceptance.md','docs/performance.md','docs/acceptance.md','docs/offline-asr.md','docs/images/sidebar.png','docs/images/reading-toolbar.png','docs/images/settings.png','docs/images/guide.png',
        'docs/images/export.png','docs/images/sidebar-dark.png','docs/images/revision.png',
        'docs/superpowers/specs/2026-11-23-语音批注设计方案.md','docs/superpowers/plans/2026-11-23-语音批注实施计划.md') {
        Copy-PackageFile (Join-Path $root $doc) $doc
    }
    $sourceName='qtbase-everywhere-src-6.8.1.tar.xz'
    Copy-PackageFile (Join-Path $QtRoot $sourceName) ('licenses/Qt/'+$sourceName)
    $licenses=Join-Path $portable 'licenses'
    & tar.exe -xf (Join-Path $QtRoot $sourceName) -C (Join-Path $licenses 'Qt') --strip-components 1 'qtbase-everywhere-src-6.8.1/LICENSES'
    if ($LASTEXITCODE -or !(Test-Path (Join-Path $licenses 'Qt/LICENSES/LGPL-3.0-only.txt'))) { throw '无法提取 Qt 授权文本。' }
    Copy-Item -LiteralPath (Join-Path $QtRoot 'sbom') -Destination (Join-Path $licenses 'Qt/sbom') -Recurse
    foreach ($part in 'gcc','winpthreads','mingw-w64') {
        Copy-Item -LiteralPath (Join-Path $QtRoot ('Tools/mingw1310_64/licenses/'+$part)) -Destination (Join-Path $licenses $part) -Recurse
    }
    [IO.File]::WriteAllLines((Join-Path $licenses 'NOTICE.txt'),[string[]]@(
        'Qt 6.8.1 (Core, Gui, Widgets, Sql, SQLite and Windows plugins) is dynamically linked.',
        'Corresponding unmodified Qt Base sources, third-party notices, license texts and build SBOM are included in Qt/.',
        'The Qt binaries and plugins may be replaced with ABI-compatible builds. See Qt/LICENSES for licenses.',
        'Source: https://download.qt.io/archive/qt/6.8/6.8.1/submodules/',
        'PDFium chromium/8165 is loaded on demand. Its version, license and component notices are in ../third-party/pdfium/.',
        'PDFium binary distribution: https://github.com/bblanchon/pdfium-binaries/releases/tag/chromium/8165',
        'MinGW-w64 13.1.0 GNU C++ and thread runtime license texts are in gcc/, winpthreads/, mingw-w64/.',
        'On-demand whisper.cpp v1.8.2 and OpenAI Whisper weights carry the MIT licenses in ../src/services/licenses/.',
        'SQLite is included by the Qt SQL driver. Its public domain dedication and source are in the Qt Base source archive.'
    ))
    $entries=@(Get-ChildItem -LiteralPath $portable -File -Recurse | Sort-Object FullName | ForEach-Object {
        [ordered]@{path=$_.FullName.Substring($portable.Length+1).Replace('\','/');size=$_.Length;sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
    })
    $release=[regex]::Match([IO.File]::ReadAllText((Join-Path $root 'CMakeLists.txt')),'project\(VoiceReview VERSION ([0-9.]+)').Groups[1].Value
    if (!$release) { throw 'CMake 项目版本无效。' }
    $manifest=ConvertTo-Json -InputObject ([ordered]@{product='VoiceReview';version=$release;files=$entries}) -Depth 5
    [IO.File]::WriteAllText((Join-Path $portable 'package-manifest.json'),$manifest,[Text.UTF8Encoding]::new($false))
    # Launch from the portable directory with no development SDK or extra Qt plugin paths.
    $saved=@{Path=$env:Path; Plugins=$env:QT_PLUGIN_PATH; Platform=$env:QT_QPA_PLATFORM; PlatformPath=$env:QT_QPA_PLATFORM_PLUGIN_PATH}
    $smoke=Join-Path $root ('.local/package-smoke-'+[Guid]::NewGuid().ToString('N'))
    try {
        $env:Path="$env:SystemRoot\System32;$env:SystemRoot;$env:SystemRoot\System32\WindowsPowerShell\v1.0"
        $env:QT_PLUGIN_PATH=$null
        $env:QT_QPA_PLATFORM_PLUGIN_PATH=$null
        $env:QT_QPA_PLATFORM='windows'
        $app=Start-Process -FilePath (Join-Path $portable 'VoiceReview.exe') -WorkingDirectory $portable -ArgumentList @('--smoke','--project',('"'+$smoke+'"')) -WindowStyle Hidden -PassThru
        if (!$app.WaitForExit(30000)) {
            $app.Kill()
            $app.WaitForExit()
            throw '便携版首次启动未在 30 秒内退出。'
        }
        if ($app.ExitCode -ne 0 -or ![IO.File]::Exists((Join-Path $smoke 'review.sqlite3'))) { throw ('便携版启动验证失败，退出码 '+$app.ExitCode) }
    } finally {
        $env:Path=$saved.Path; $env:QT_PLUGIN_PATH=$saved.Plugins
        $env:QT_QPA_PLATFORM=$saved.Platform; $env:QT_QPA_PLATFORM_PLUGIN_PATH=$saved.PlatformPath
        $smokePath=[IO.Path]::GetFullPath($smoke)
        if ([IO.Path]::GetDirectoryName($smokePath) -eq (Join-Path $root '.local') -and
            [IO.Path]::GetFileName($smokePath) -match '^package-smoke-[a-f0-9]{32}$' -and (Test-Path -LiteralPath $smokePath)) {
            Remove-Item -LiteralPath $smokePath -Recurse -Force
        }
    }
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip=Join-Path $stage ($Name+'.zip')
    $manifestPath=Join-Path $portable 'package-manifest.json'
    $manifestItem=@{path='package-manifest.json';size=([IO.FileInfo]$manifestPath).Length;sha256=(Get-FileHash -LiteralPath $manifestPath -Algorithm SHA256).Hash}
    $payload=$entries+@($manifestItem)
    $writer=[IO.Compression.ZipFile]::Open($zip,[IO.Compression.ZipArchiveMode]::Create)
    try {
        # .NET Framework's CreateFromDirectory may write backslashes to ZIP entry names.
        foreach ($item in $payload) {
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($writer,(Join-Path $portable $item.path),($Name+'/'+$item.path),[IO.Compression.CompressionLevel]::Optimal)
        }
    } finally { $writer.Dispose() }
    $archive=[IO.Compression.ZipFile]::OpenRead($zip)
    try {
        foreach ($item in $payload) {
            $entry=$archive.GetEntry($Name+'/'+$item.path)
            if (!$entry -or $entry.Length -ne $item.size) { throw ('ZIP 缺件或长度不符：'+$item.path) }
            $stream=$entry.Open()
            try { $actual=(Get-FileHash -InputStream $stream -Algorithm SHA256).Hash } finally { $stream.Dispose() }
            if ($actual -ine $item.sha256) { throw ('ZIP 内文件校验失败：'+$item.path) }
        }
    } finally { $archive.Dispose() }
    $digest=(Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText(($zip+'.sha256'),($digest+'  '+$Name+'.zip'+[Environment]::NewLine),[Text.UTF8Encoding]::new($false))
    [IO.Directory]::Move($portable,$final)
    $publishedZip=$false
    try {
        [IO.File]::Move($zip,($final+'.zip'))
        $publishedZip=$true
        [IO.File]::Move(($zip+'.sha256'),($final+'.zip.sha256'))
    } catch {
        if ($publishedZip) { [IO.File]::Move(($final+'.zip'),$zip) }
        [IO.Directory]::Move($final,$portable)
        throw
    }
    Write-Output "Portable: $final"
    Write-Output "ZIP: $final.zip"
    Write-Output "SHA-256: $digest"
} finally {
    if ([IO.Directory]::Exists($stage) -and [IO.Path]::GetDirectoryName($stage) -eq $Destination) { [IO.Directory]::Delete($stage,$true) }
}
