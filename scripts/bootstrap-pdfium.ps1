param([string]$Destination=(Join-Path $PSScriptRoot '../.deps/pdfium'))
$ErrorActionPreference='Stop'
$installation=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
$archiveDigest='ca7338ae7779b8b1b82f4580305c4d762d214f8df1d54b47647fe3cc75989ded'
$dllDigest='31d249b8535dd5f351ae7f4b714dc4bb1d76b6069b321a309bc99271dd65f566'
$dll=Join-Path $installation 'bin/pdfium.dll'
if ((Test-Path -LiteralPath $dll) -and (Get-FileHash -LiteralPath $dll).Hash -eq $dllDigest -and
    (Test-Path -LiteralPath (Join-Path $installation 'licenses/pdfium.txt')) -and
    (Test-Path -LiteralPath (Join-Path $installation 'include/fpdf_text.h'))) { return }
[void][IO.Directory]::CreateDirectory($installation)
$archive=Join-Path ([IO.Path]::GetDirectoryName($installation)) 'pdfium-8165-win-x64.tgz'
if (!(Test-Path -LiteralPath $archive) -or (Get-FileHash -LiteralPath $archive).Hash -ne $archiveDigest) {
    $partial=$archive+'.'+[Guid]::NewGuid().ToString('N')+'.tmp'
    try {
        & curl.exe --fail --silent --show-error --location --retry 2 --connect-timeout 20 --max-time 300 'https://github.com/bblanchon/pdfium-binaries/releases/download/chromium/8165/pdfium-win-x64.tgz' --output $partial
        if ($LASTEXITCODE -or (Get-FileHash -LiteralPath $partial).Hash -ne $archiveDigest) { throw 'PDFium archive verification failed.' }
        [IO.File]::Copy($partial,$archive,$true)
    } finally { if ([IO.File]::Exists($partial)) { [IO.File]::Delete($partial) } }
}
& tar.exe -xf $archive -C $installation
if ($LASTEXITCODE -or (Get-FileHash -LiteralPath $dll).Hash -ne $dllDigest) { throw 'PDFium extraction failed.' }
