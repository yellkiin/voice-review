[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('VSCode')][string]$Editor,
    [Parameter(Mandatory)][string]$SourceRoot,
    [string]$ExtensionsRoot
)
$ErrorActionPreference='Stop'
$source=Join-Path (Get-Item -LiteralPath $SourceRoot).FullName 'bridges/vscode'
$payload=@('anchors.js','extension.js','package.json')
foreach($name in $payload) {
    $item=Get-Item -LiteralPath (Join-Path $source $name)
    if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {throw "扩展源文件类型异常：$name"}
}
$manifest=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $source 'package.json') | ConvertFrom-Json
if($manifest.publisher -cne 'voice-review-local' -or $manifest.name -cne 'voice-review-selection' -or
   $manifest.version -cnotmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$' -or $manifest.main -cne './extension.js') {
    throw '本地扩展标识、版本或入口与安装包不符。'
}
$allowed=@('name','displayName','description','version','publisher','engines','activationEvents','extensionKind','main','capabilities')
if(@($manifest.PSObject.Properties.Name | Where-Object {$_ -cnotin $allowed}).Count){throw '本地扩展清单包含未声明字段。'}
$custom=$PSBoundParameters.ContainsKey('ExtensionsRoot')
if(!$ExtensionsRoot){$ExtensionsRoot=Join-Path ([Environment]::GetFolderPath('UserProfile')) '.vscode/extensions'}
$base=[IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($ExtensionsRoot)).FullName
$name='voice-review-local.voice-review-selection-'+$manifest.version
$dest=Join-Path $base $name
function Assert-Installed {
    $existing=Get-Item -LiteralPath $dest -Force
    if(!$existing.PSIsContainer -or ($existing.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw '同名目标不是普通扩展目录。'}
    foreach($file in $payload) {
        $installed=Get-Item -LiteralPath (Join-Path $dest $file) -Force
        if($installed.PSIsContainer -or ($installed.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw "扩展目标类型异常：$file"}
        if($file -eq 'package.json'){
            # VS Code adds its own __metadata and reformats the manifest on install.
            $actual=Get-Content -Raw -Encoding UTF8 -LiteralPath $installed.FullName | ConvertFrom-Json
            $actual.PSObject.Properties.Remove('__metadata')
            $equal=($actual | ConvertTo-Json -Depth 12 -Compress) -ceq ($manifest | ConvertTo-Json -Depth 12 -Compress)
        }else{
            $equal=(Get-FileHash -Algorithm SHA256 -LiteralPath $installed.FullName).Hash -eq
                   (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $source $file)).Hash
        }
        if(!$equal) {
            throw "已安装版本的文件与本地安装包不同，安装已停止：$file"
        }
    }
}
$cmd=Get-Command code.cmd -ErrorAction SilentlyContinue
$cli=if($cmd){$cmd.Source}else{
    foreach($key in @('HKCU:\Software\Microsoft\Windows\CurrentVersion\App Paths\Code.exe','HKLM:\Software\Microsoft\Windows\CurrentVersion\App Paths\Code.exe')){
        if(Test-Path -LiteralPath $key){
            $exe=(Get-Item -LiteralPath $key).GetValue('')
            $candidate=Join-Path (Split-Path $exe.Trim('"') -Parent) 'bin/code.cmd'
            if(Test-Path -LiteralPath $candidate){$candidate;break}
        }
    }
}
if(!$cli){throw '未找到桌面 VS Code 的 code.cmd，请先安装 VS Code。'}
$codeRoot=Split-Path (Split-Path $cli -Parent) -Parent
$codeExe=Join-Path $codeRoot 'Code.exe'
# Resolve the same official CLI entry as code.cmd. Invoke the executable
# directly so a literal &, %, or parentheses in a user path cannot be
# interpreted as a batch command.
$launcher=[IO.File]::ReadAllText($cli)
$entry=[regex]::Match($launcher,'(?i)"%~dp0\.\.\\((?:[0-9a-f]+\\)?resources\\app\\out\\cli\.js)"')
if(!$entry.Success){throw '无法识别当前 VS Code 的官方命令行入口。'}
$js=Join-Path $codeRoot $entry.Groups[1].Value
if(!(Test-Path -LiteralPath $codeExe -PathType Leaf) -or !(Test-Path -LiteralPath $js -PathType Leaf)){throw 'VS Code 命令行文件缺失。'}
function Invoke-CodeCli([string[]]$Arguments) {
    $start=[Diagnostics.ProcessStartInfo]::new()
    $start.FileName=$codeExe
    $quoted=foreach($arg in (@($js)+$Arguments)){
        if($arg.Contains('"')){throw '路径包含无效的双引号。'}
        '"'+($arg -replace '(\\+)$','$1$1')+'"'
    }
    $start.Arguments=$quoted -join ' '
    $start.UseShellExecute=$false
    $start.CreateNoWindow=$true
    $start.RedirectStandardOutput=$true
    $start.RedirectStandardError=$true
    $start.StandardOutputEncoding=[Text.Encoding]::UTF8
    $start.StandardErrorEncoding=[Text.Encoding]::UTF8
    $start.EnvironmentVariables['ELECTRON_RUN_AS_NODE']='1'
    $start.EnvironmentVariables.Remove('VSCODE_DEV')
    $process=[Diagnostics.Process]::Start($start)
    try {
        $output=$process.StandardOutput.ReadToEndAsync()
        $errors=$process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        if($process.ExitCode){throw ("VS Code 命令失败："+$errors.Result+' '+$output.Result)}
        return ($output.Result -split '\r?\n')
    }finally {$process.Dispose()}
}
$stageName='voice-review-install-'+[guid]::NewGuid().ToString('N')
$tempBase=[IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
$stage=Join-Path $tempBase $stageName
$null=New-Item -ItemType Directory -Path $stage
try {
    $options=@('--extensions-dir',$base)
    if($custom){$options+=@('--user-data-dir',(Join-Path $stage 'profile'))}
    $identity='voice-review-local.voice-review-selection@'+$manifest.version
    if(Test-Path -LiteralPath $dest) {
        Assert-Installed
        $registered=@(Invoke-CodeCli ($options+@('--list-extensions','--show-versions')))
        if($registered -contains $identity){
            Write-Output ("VS Code 选区扩展 "+$manifest.version+" 已安装。")
            return
        }
        throw '同名扩展目录已存在但未在 VS Code 中登记。请先移开该目录，再重新安装。'
    }
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $vsix=Join-Path $stage ($name+'.vsix')
    $archive=[IO.Compression.ZipFile]::Open($vsix,[IO.Compression.ZipArchiveMode]::Create)
    try{
        foreach($file in $payload){
            $null=[IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive,(Join-Path $source $file),('extension/'+$file))
        }
        $meta='<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011"><Metadata><Identity Language="en-US" Id="voice-review-selection" Version="'+$manifest.version+'" Publisher="voice-review-local"/><DisplayName>Voice Review Selection</DisplayName><Description xml:space="preserve">Local editor selection bridge</Description><Categories>Other</Categories><Properties><Property Id="Microsoft.VisualStudio.Code.Engine" Value="^1.90.0"/></Properties></Metadata><Installation><InstallationTarget Id="Microsoft.VisualStudio.Code"/></Installation><Dependencies/><Assets><Asset Type="Microsoft.VisualStudio.Code.Manifest" Path="extension/package.json" Addressable="true"/></Assets></PackageManifest>'
        $mime='<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="json" ContentType="application/json"/><Default Extension="js" ContentType="application/javascript"/><Default Extension="vsixmanifest" ContentType="text/xml"/></Types>'
        foreach($entry in @(@('extension.vsixmanifest',$meta),@('[Content_Types].xml',$mime))){
            $writer=[IO.StreamWriter]::new($archive.CreateEntry($entry[0]).Open(),[Text.UTF8Encoding]::new($false))
            try{$writer.Write($entry[1])}finally{$writer.Dispose()}
        }
    }finally{$archive.Dispose()}
    $null=Invoke-CodeCli ($options+@('--install-extension',$vsix))
    # The CLI extracts our outer transport manifest. It is not part of the
    # editor payload. Remove only that exact newly created copy.
    Assert-Installed
    $transport=Join-Path $dest '.vsixmanifest'
    if(Test-Path -LiteralPath $transport) {
        $item=Get-Item -LiteralPath $transport -Force
        if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
            [IO.File]::ReadAllText($item.FullName) -cne $meta){throw '安装元数据与本地 VSIX 不符。'}
        Remove-Item -LiteralPath $transport -Force
    }
    $registered=@(Invoke-CodeCli ($options+@('--list-extensions','--show-versions')))
    if($registered -notcontains $identity){
        throw 'VS Code 未返回已安装扩展的预期版本。'
    }
    Write-Output ("已安装 VS Code 选区扩展 "+$manifest.version+"，请重新加载 VS Code 窗口。")
} finally {
    if((Test-Path -LiteralPath $stage) -and [IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($stage)) -eq $tempBase -and
       [IO.Path]::GetFileName($stage) -eq $stageName -and !((Get-Item -LiteralPath $stage -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        Remove-Item -LiteralPath $stage -Recurse -Force
    }
}
