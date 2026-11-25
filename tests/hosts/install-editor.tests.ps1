param([switch]$CheckVSCode)
$ErrorActionPreference='Stop'
$root=(Resolve-Path "$PSScriptRoot/../..").Path
$script=Join-Path $root 'scripts/install-editor.ps1'
if(!(Test-Path -LiteralPath $script)){throw 'Missing user-scoped local extension installer'}
$fixture=Join-Path ([IO.Path]::GetTempPath()) ('voice-ext-test-'+[guid]::NewGuid().ToString('N'))
$null=New-Item -ItemType Directory -Path $fixture
$install=Join-Path $fixture 'extensions'
$other=Join-Path $install 'other-publisher.extension-1.2.3'
$null=New-Item -ItemType Directory -Path $other -Force
[IO.File]::WriteAllText((Join-Path $other 'keep'),'other extension')
$manifest=Get-Content -Raw -Encoding UTF8 -LiteralPath "$root/bridges/vscode/package.json" | ConvertFrom-Json
$dest=Join-Path $install ('voice-review-local.voice-review-selection-'+$manifest.version)
try {
    if($CheckVSCode){
        $cli=(Get-Command code.cmd -ErrorAction Stop).Source
        $null=& $cli --user-data-dir "$fixture/profile" --extensions-dir $install --list-extensions --show-versions
        if($LASTEXITCODE){throw 'Could not initialize isolated VS Code extension profile'}
        $old=Join-Path $fixture 'previous'
        $null=New-Item -ItemType Directory -Path "$old/bridges/vscode" -Force
        Copy-Item -Path "$root/bridges/vscode/*" -Destination "$old/bridges/vscode"
        $oldManifest=Get-Content -Raw -Encoding UTF8 -LiteralPath "$old/bridges/vscode/package.json" | ConvertFrom-Json
        $oldManifest.version='1.1.1'
        $oldManifest | ConvertTo-Json -Depth 12 | Set-Content -Encoding UTF8 -LiteralPath "$old/bridges/vscode/package.json"
        & $script -Editor VSCode -SourceRoot $old -ExtensionsRoot $install
    }
    & $script -Editor VSCode -SourceRoot $root -ExtensionsRoot $install
    if($CheckVSCode){
        $actualInstalled=@(& $cli --user-data-dir "$fixture/profile" --extensions-dir $install --list-extensions --show-versions)
        if($actualInstalled -notcontains ('voice-review-local.voice-review-selection@'+$manifest.version)){throw 'Real VS Code CLI did not discover the installed extension'}
        if($actualInstalled -contains 'voice-review-local.voice-review-selection@1.1.1'){throw 'The superseded extension is still active in the profile'}
        'PASS installed local extension discovered by VS Code CLI'
    }
    if(!(Test-Path -LiteralPath "$dest/package.json")){throw 'Extension not installed'}
    $wanted=@('anchors.js','extension.js','package.json')
    $actual=@(Get-ChildItem -Force -LiteralPath $dest | Select-Object -ExpandProperty Name | Sort-Object)
    if(Compare-Object $actual $wanted){throw ("Installer payload mismatch: "+($actual -join ', '))}
    foreach($name in $wanted) {
        if($name -eq 'package.json'){
            $registered=Get-Content -Raw -Encoding UTF8 -LiteralPath "$dest/$name" | ConvertFrom-Json
            $registered.PSObject.Properties.Remove('__metadata')
            if(($registered | ConvertTo-Json -Depth 12 -Compress) -cne ($manifest | ConvertTo-Json -Depth 12 -Compress)){throw 'Installed manifest changed'}
            continue
        }
        if((Get-FileHash -LiteralPath "$dest/$name").Hash -ne (Get-FileHash -LiteralPath "$root/bridges/vscode/$name").Hash){throw 'Payload changed'}
    }
    $timestamp=(Get-Item -LiteralPath "$dest/extension.js").LastWriteTimeUtc
    & $script -Editor VSCode -SourceRoot $root -ExtensionsRoot $install
    if((Get-Item -LiteralPath "$dest/extension.js").LastWriteTimeUtc -ne $timestamp){throw 'Idempotent install rewrote a file'}
    [IO.File]::WriteAllText("$dest/extension.js",'user modification')
    $blocked=$false
    try {& $script -Editor VSCode -SourceRoot $root -ExtensionsRoot $install} catch {$blocked=$true}
    if(!$blocked -or [IO.File]::ReadAllText("$dest/extension.js") -ne 'user modification'){throw 'Existing changed file was overwritten'}
    if([IO.File]::ReadAllText("$other/keep") -ne 'other extension'){throw 'Unrelated extension was modified'}
    $literal=Join-Path $fixture 'extensions&local'
    & $script -Editor VSCode -SourceRoot $root -ExtensionsRoot $literal
    if(!(Test-Path -LiteralPath (Join-Path $literal ('voice-review-local.voice-review-selection-'+$manifest.version+'/extension.js')))){throw 'Literal path handling failed'}
    $invalid=Join-Path $fixture 'invalid'
    $null=New-Item -ItemType Directory -Path "$invalid/bridges/vscode" -Force
    foreach($name in $wanted){Copy-Item -LiteralPath "$root/bridges/vscode/$name" -Destination "$invalid/bridges/vscode/$name"}
    $manifest.version='../unexpected'
    $manifest | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath "$invalid/bridges/vscode/package.json"
    $blocked=$false
    try {& $script -Editor VSCode -SourceRoot $invalid -ExtensionsRoot $install}catch{$blocked=$true}
    if(!$blocked){throw 'Malformed extension version accepted'}
    'PASS installer: exact payload, idempotence, conflicts, unrelated extension, malformed version'
} finally {
    $folder=[IO.Path]::GetFullPath($fixture)
    if([IO.Path]::GetDirectoryName($folder) -eq [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') -and
        [IO.Path]::GetFileName($folder) -match '^voice-ext-test-[0-9a-f]{32}$'){Remove-Item -LiteralPath $folder -Recurse -Force}
}
