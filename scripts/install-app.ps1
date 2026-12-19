param(
    [ValidateSet('Install','Uninstall')][string]$Action='Install',
    [string]$InstallDirectory=(Join-Path $env:LOCALAPPDATA 'Programs/VoiceReview'),
    [string]$StartMenuDirectory=(Join-Path ([Environment]::GetFolderPath('Programs')) '语音批注'),
    [ValidatePattern('^VoiceReview(?:-Test-[a-fA-F0-9]{32})?$')][string]$RegistrationName='VoiceReview'
)
$ErrorActionPreference='Stop'
$homeDir=[IO.Path]::GetFullPath($InstallDirectory).TrimEnd('\')
$menu=[IO.Path]::GetFullPath($StartMenuDirectory).TrimEnd('\')
$versionsDir=Join-Path $homeDir 'versions'
$stateFile=Join-Path $homeDir 'install-state.json'
$regPath='Software\Microsoft\Windows\CurrentVersion\Uninstall\'+$RegistrationName
$utf8=[Text.UTF8Encoding]::new($false)

function Open-UninstallFile([string]$File,[IO.FileAccess]$Access='ReadWrite',[IO.FileShare]$Share='Delete') {
    $elapsed=[Diagnostics.Stopwatch]::StartNew()
    while ($true) {
        try { return [IO.File]::Open($File,'Open',$Access,$Share) }
        catch [IO.IOException] {
            if (($_.Exception.GetBaseException().HResult -band 65535) -notin 32,33) { throw }
            if ($elapsed.ElapsedMilliseconds -ge 2000) { throw ('请关闭占用安装文件的程序后重试：'+[IO.Path]::GetFileName($File)) }
            Start-Sleep -Milliseconds 100
        }
    }
}
function Get-FileDigest([string]$File) {
    $reader=if ($Action -eq 'Uninstall') {
        Open-UninstallFile $File 'Read' ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)
    } else { [IO.File]::OpenRead($File) }
    $algo=[Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($algo.ComputeHash($reader)).Replace('-','').ToLowerInvariant() }
    finally { $algo.Dispose(); $reader.Dispose() }
}
function Get-ManagedPath([string]$Base,[string]$Relative) {
    if (!$Relative -or [IO.Path]::IsPathRooted($Relative) -or $Relative.Contains(':') -or
        $Relative -match '(^|[\\/])(\.|\.\.)([\\/]|$)') { throw '安装清单包含无效路径。' }
    $full=[IO.Path]::GetFullPath((Join-Path $Base $Relative))
    if (!$full.StartsWith($Base.TrimEnd('\')+'\',[StringComparison]::OrdinalIgnoreCase)) { throw '安装清单路径越界。' }
    $candidate=$full
    while ($candidate -and $candidate.Length -ge $Base.Length) {
        if (([IO.Directory]::Exists($candidate) -or [IO.File]::Exists($candidate)) -and
            ([IO.File]::GetAttributes($candidate) -band [IO.FileAttributes]::ReparsePoint)) { throw "安装路径含链接：$candidate" }
        $candidate=[IO.Path]::GetDirectoryName($candidate)
    }
    return $full
}
function Read-Manifest([string]$VersionDir) {
    $m=[IO.File]::ReadAllText((Get-ManagedPath $VersionDir 'package-manifest.json'),$utf8) | ConvertFrom-Json
    if ($m.product -cne 'VoiceReview' -or $m.version -notmatch '^\d+\.\d+\.\d+(?:[-.][A-Za-z0-9.-]+)?$' -or
        $m.files -isnot [array] -or !($m.files.path -contains 'VoiceReview.exe') -or !($m.files.path -contains 'scripts/install-app.ps1')) { throw '无效的 VoiceReview 安装清单。' }
    return $m
}
function Get-VersionDirectory([string]$Id) {
    if ($Id -notmatch '^\d+\.\d+\.\d+(?:[-.][A-Za-z0-9.-]+)?-[a-f0-9]{16}$') { throw '安装版本标识无效。' }
    return Get-ManagedPath $homeDir ('versions/'+$Id)
}
function Save-InstallState($State) {
    $staged=$stateFile+'.'+[Guid]::NewGuid().ToString('N')+'.tmp'
    try {
        [IO.File]::WriteAllText($staged,(ConvertTo-Json -InputObject $State -Depth 4),$utf8)
        if ([IO.File]::Exists($stateFile)) { [IO.File]::Replace($staged,$stateFile,[Management.Automation.Language.NullString]::Value) }
        else { [IO.File]::Move($staged,$stateFile) }
    } finally { if ([IO.File]::Exists($staged)) { [IO.File]::Delete($staged) } }
}
function Remove-EmptyFolder([string]$Path) {
    if ([IO.Directory]::Exists($Path) -and [IO.Directory]::GetFileSystemEntries($Path).Length -eq 0) { [IO.Directory]::Delete($Path) }
}
function Get-RegistryOwner {
    $reg=[Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($regPath)
    if ($reg) { try { return [string]$reg.GetValue('InstallLocation','') } finally { $reg.Dispose() } }
}
function Set-Launchers([string]$VersionDir,[string]$Version) {
    $app=Join-Path $VersionDir 'VoiceReview.exe'
    [void][IO.Directory]::CreateDirectory($menu)
    $link=Join-Path $menu '语音批注.lnk'
    $shell=New-Object -ComObject WScript.Shell
    $shortcut=$shell.CreateShortcut($link)
    if ([IO.File]::Exists($link) -and !$shortcut.TargetPath.StartsWith($versionsDir+'\',[StringComparison]::OrdinalIgnoreCase)) { throw '同名开始菜单快捷方式属于其他程序。' }
    $shortcut.TargetPath=$app
    $shortcut.WorkingDirectory=$VersionDir
    $shortcut.Description='语音批注'
    $shortcut.Save()
    $remove='powershell.exe -NoProfile -ExecutionPolicy Bypass -File "'+(Join-Path $VersionDir 'scripts/install-app.ps1')+'" -Action Uninstall -InstallDirectory "'+$homeDir+'" -StartMenuDirectory "'+$menu+'" -RegistrationName '+$RegistrationName
    $reg=[Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($regPath)
    try {
        foreach($pair in @(@('DisplayName','语音批注'),@('DisplayVersion',$Version),@('InstallLocation',$homeDir),@('DisplayIcon',$app),@('UninstallString',$remove))) {
            $reg.SetValue($pair[0],$pair[1],[Microsoft.Win32.RegistryValueKind]::String)
        }
        $reg.SetValue('NoModify',1,[Microsoft.Win32.RegistryValueKind]::DWord)
        $reg.SetValue('NoRepair',1,[Microsoft.Win32.RegistryValueKind]::DWord)
    } finally { $reg.Dispose() }
}

$mutex=[Threading.Mutex]::new($false,('Local\'+$RegistrationName+'-installer'))
$held=$false
$stage=$null
$leases=[Collections.Generic.List[IO.FileStream]]::new()
try {
    try {$held=$mutex.WaitOne(0)} catch [Threading.AbandonedMutexException] {$held=$true}
    if (!$held) { throw '另一项安装操作正在运行。' }
    [void](Get-ManagedPath $homeDir 'install-state.json')
    $registryOwner=Get-RegistryOwner
    if ($registryOwner -and $registryOwner -ine $homeDir) { throw '此注册项属于另一个安装目录。' }
    $state=$null
    if ([IO.File]::Exists($stateFile)) {
        $state=[IO.File]::ReadAllText($stateFile,$utf8) | ConvertFrom-Json
        if ($state.product -cne 'VoiceReview' -or $state.registration -ine $RegistrationName -or $state.menu -ine $menu) { throw '安装目录或注册信息与当前操作不符。' }
    }
    if ($Action -eq 'Install') {
        $src=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
        $manifest=Read-Manifest $src
        $manifestHash=Get-FileDigest (Join-Path $src 'package-manifest.json')
        $id=$manifest.version+'-'+$manifestHash.Substring(0,16)
        $versionDir=Get-VersionDirectory $id
        if (!$state -and [IO.Directory]::Exists($versionDir)) { throw '目标版本目录已存在，但没有可核验的安装记录。' }
        [void][IO.Directory]::CreateDirectory($versionsDir)
        $stage=Join-Path $versionsDir ('.setup-'+[Guid]::NewGuid().ToString('N'))
        [void][IO.Directory]::CreateDirectory($stage)
        foreach ($item in $manifest.files) {
            $from=Get-ManagedPath $src $item.path
            $to=Get-ManagedPath $stage $item.path
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($to))
            [IO.File]::Copy($from,$to)
            if (([IO.FileInfo]$to).Length -ne $item.size -or (Get-FileDigest $to) -ne $item.sha256) { throw ('安装文件校验失败：'+$item.path) }
            if ([IO.Directory]::Exists($versionDir) -and (Get-FileDigest (Get-ManagedPath $versionDir $item.path)) -ne $item.sha256) { throw '已安装版本的文件发生改变。' }
        }
        [IO.File]::Copy((Join-Path $src 'package-manifest.json'),(Join-Path $stage 'package-manifest.json'))
        if (![IO.Directory]::Exists($versionDir)) { [IO.Directory]::Move($stage,$versionDir) }
        $installed=@()
        if ($state) { $installed=@($state.versions) }
        if ($installed -notcontains $id) { $installed+=@($id) }
        Save-InstallState @{product='VoiceReview';active=$id;versions=$installed;registration=$RegistrationName;menu=$menu}
        Set-Launchers $versionDir $manifest.version
        Write-Output ('已安装 '+$manifest.version+'　'+$versionDir)
    } else {
        if (!$state) { Write-Output '此目录没有已登记的安装。'; return }
        $folders=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        foreach ($id in $state.versions) {
            $versionDir=Get-VersionDirectory $id
            if (![IO.Directory]::Exists($versionDir)) { continue }
            $manifestPath=Get-ManagedPath $versionDir 'package-manifest.json'
            if (!(Get-FileDigest $manifestPath).StartsWith($id.Substring($id.Length-16))) { throw '安装清单已改变，已停止卸载。' }
            $manifest=Read-Manifest $versionDir
            foreach ($item in $manifest.files) {
                $file=Get-ManagedPath $versionDir $item.path
                $parent=[IO.Path]::GetDirectoryName($file)
                while($parent -and $parent.Length -gt $versionDir.Length) { [void]$folders.Add($parent); $parent=[IO.Path]::GetDirectoryName($parent) }
                if (![IO.File]::Exists($file) -or (Get-FileDigest $file) -ne $item.sha256) { continue }
                # A running executable can permit an exclusive read. A write-capable
                # handle detects loaded images and keeps new readers out until deletion.
                $leases.Add((Open-UninstallFile $file))
            }
            $leases.Add((Open-UninstallFile $manifestPath))
            [void]$folders.Add($versionDir)
        }
        $link=Join-Path $menu '语音批注.lnk'
        if ([IO.File]::Exists($link)) {
            $shell=New-Object -ComObject WScript.Shell
            if ($shell.CreateShortcut($link).TargetPath.StartsWith($versionsDir+'\',[StringComparison]::OrdinalIgnoreCase)) { $leases.Add((Open-UninstallFile $link)) }
        }
        $leases.Add((Open-UninstallFile $stateFile))
        foreach ($file in $leases) { [IO.File]::Delete($file.Name) }
        foreach ($file in $leases) { $file.Dispose() }
        $leases.Clear()
        # Only remove a playback command owned by one of the just-uninstalled versions.
        $protocol = 'Software\Classes\voicereview'
        $owner = [Microsoft.Win32.Registry]::GetValue("HKEY_CURRENT_USER\$protocol",'VoiceReviewOwner','')
        $command = [Microsoft.Win32.Registry]::GetValue("HKEY_CURRENT_USER\$protocol\shell\open\command",'','')
        if ($owner -ceq 'VoiceReview') {
            foreach ($id in $state.versions) {
                $exe = Join-Path (Get-VersionDirectory $id) 'VoiceReview.exe'
                if ($command -ieq ('"'+$exe+'" --play-link "%1"')) {
                    [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree($protocol,$false)
                    break
                }
            }
        }
        if ($registryOwner -ieq $homeDir) { [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKey($regPath,$false) }
        foreach($folder in ($folders | Sort-Object Length -Descending)) { Remove-EmptyFolder $folder }
        Remove-EmptyFolder $versionsDir
        Remove-EmptyFolder $homeDir
        Remove-EmptyFolder $menu
        Write-Output '已卸载程序。录音、批注库、个人模型和凭据已保留。'
    }
} finally {
    foreach ($file in $leases) { $file.Dispose() }
    if ($stage -and [IO.Directory]::Exists($stage) -and [IO.Path]::GetDirectoryName($stage) -eq $versionsDir) { [IO.Directory]::Delete($stage,$true) }
    if ($Action -eq 'Install' -and ![IO.File]::Exists($stateFile) -and $stage) { Remove-EmptyFolder $versionsDir; Remove-EmptyFolder $homeDir }
    if ($held) { $mutex.ReleaseMutex() }
    $mutex.Dispose()
}
