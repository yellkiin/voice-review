$whisperVersion = '1.8.2'
$whisperArchive = @{Size=3832432; Sha='b1514ebc099765e39fa37eb780b92a140a94c86bb0b3b3d98226b38825979732'}
$whisperModels = @{
    base=@{Size=147951465; Sha='60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe'}
    small=@{Size=487601967; Sha='1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b'}
    'large-v3-turbo-q5_0'=@{Size=574041195; Sha='394221709cd5ad1f40c46e6031ca61bce88931e6e088c188294c6d5a55ffa7e2'; Ranged=$true}
}

function Get-WhisperPaths([string]$Model) {
    if (!$Model) { $Model='base' }
    if (!$whisperModels.ContainsKey($Model)) { throw '请在设置中选择支持的本地语音模型。' }
    $root = Join-Path $env:LOCALAPPDATA 'VoiceReview\whisper'
    return @{
        Root=$root; Name=$Model; Engine=(Join-Path $root ('engine-' + $whisperVersion))
        Model=(Join-Path $root ('ggml-' + $Model + '.bin')); Expected=$whisperModels[$Model]
    }
}

function Assert-WhisperFile([string]$Path, $Expected) {
    if (([IO.FileInfo]$Path).Length -ne $Expected.Size) { throw '文件大小校验失败，请重新获取完整的官方模型或运行包。' }
    $digest = [Security.Cryptography.SHA256]::Create()
    $file = [IO.File]::OpenRead($Path)
    try { $hex = [BitConverter]::ToString($digest.ComputeHash($file)).Replace('-','') }
    finally { $file.Dispose(); $digest.Dispose() }
    if ($hex -ne $Expected.Sha) { throw '官方文件 SHA-256 校验失败。' }
}

function Receive-WhisperRanges([string]$Url, [string]$Destination, [long]$Size, [int]$ChunkSize=16MB) {
    $output = [IO.File]::Create($Destination)
    try {
        while ($output.Position -lt $Size) {
            $first = $output.Position
            $last = [Math]::Min($first+$ChunkSize,$Size)-1
            $request = [Net.HttpWebRequest]::Create($Url)
            $request.AddRange([long]$first,[long]$last)
            $response = $request.GetResponse()
            try {
                if ($first -eq 0 -and [int]$response.StatusCode -eq 200) {
                    $last = $Size-1
                } elseif ([int]$response.StatusCode -ne 206 -or $response.Headers['Content-Range'] -ne "bytes $first-$last/$Size") {
                    throw '下载服务器返回了错误的模型区间。'
                }
                $response.GetResponseStream().CopyTo($output)
                if ($output.Position -ne $last+1) { throw '模型区间下载不完整。' }
            } finally { $response.Dispose() }
        }
    } finally { $output.Dispose() }
}

function Receive-WhisperFile([string]$Url, [string]$SourcePath, [string]$Destination, $Expected) {
    if ($SourcePath) { [IO.File]::Copy($SourcePath,$Destination) }
    elseif ($Expected.ContainsKey('Ranged')) { Receive-WhisperRanges $Url $Destination $Expected.Size }
    else {
        $client = [Net.WebClient]::new()
        try { $client.DownloadFile($Url, $Destination) }
        catch { throw ('下载失败。可使用官方文件离线导入。' + $_.Exception.GetBaseException().Message) }
        finally { $client.Dispose() }
    }
    Assert-WhisperFile $Destination $Expected
}

function Get-WhisperCli([string]$Engine) {
    if ([IO.Directory]::Exists($Engine)) {
        $match = @(Get-ChildItem -LiteralPath $Engine -Recurse -File -Filter 'whisper-cli.exe')
        if ($match.Count -eq 1) { return $match[0].FullName }
    }
}

function Install-Whisper($Options) {
    $paths = Get-WhisperPaths $Options.model
    $root = [IO.Path]::GetFullPath($paths.Root)
    [void][IO.Directory]::CreateDirectory($root)
    $stage = $root
    if ($Options.installStage) {
        if ($Options.installStage -notmatch '\Ainstall-[a-zA-Z0-9]{6}\z') { throw '无效的下载目录。' }
        $stage = Join-Path $root $Options.installStage
        if (![IO.Directory]::Exists($stage)) { throw '下载目录已关闭。' }
    }
    $work = Join-Path $stage ('install-' + [Guid]::NewGuid().ToString('N'))
    [void][IO.Directory]::CreateDirectory($work)
    try {
        if (!(Get-WhisperCli $paths.Engine)) {
            $archive = Join-Path $work 'engine.zip'
            Receive-WhisperFile "https://github.com/ggml-org/whisper.cpp/releases/download/v$whisperVersion/whisper-bin-x64.zip" $Options.archivePath $archive $whisperArchive
            Add-Type -AssemblyName System.IO.Compression.FileSystem
            $expanded = Join-Path $work 'engine'
            [IO.Compression.ZipFile]::ExtractToDirectory($archive,$expanded)
            if (!(Get-WhisperCli $expanded)) { throw '运行包内缺少 whisper-cli.exe。' }
            try { [IO.Directory]::Move($expanded,$paths.Engine) }
            catch { if (!(Get-WhisperCli $paths.Engine)) { throw } }
        }
        $valid = $false
        if ([IO.File]::Exists($paths.Model)) {
            try { Assert-WhisperFile $paths.Model $paths.Expected; $valid=$true } catch {}
        }
        if (!$valid) {
            $staged = Join-Path $work 'model.bin'
            $url = 'https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-' + $paths.Name + '.bin?download=true'
            Receive-WhisperFile $url $Options.modelPath $staged $paths.Expected
            if ([IO.File]::Exists($paths.Model)) { [IO.File]::Replace($staged,$paths.Model,[Management.Automation.Language.NullString]::Value) }
            else {
                try { [IO.File]::Move($staged,$paths.Model) }
                catch { Assert-WhisperFile $paths.Model $paths.Expected }
            }
        }
        return $root
    } finally {
        if ([IO.Directory]::Exists($work) -and [IO.Path]::GetDirectoryName($work) -eq $stage) { [IO.Directory]::Delete($work,$true) }
    }
}

function Invoke-WhisperText($Options) {
    $paths = Get-WhisperPaths $Options.model
    $cli = Get-WhisperCli $paths.Engine
    if (!$cli -or ![IO.File]::Exists($paths.Model)) { throw '请先安装所选的本地语音模型。' }
    Assert-WhisperFile $paths.Model $paths.Expected
    $language = [string]$Options.language
    if (!$language) { $language = 'auto' }
    if ($language -notmatch '^(auto|[a-z]{2,3})$') { throw '语言代码无效。' }
    $inputWave = [IO.Path]::GetFullPath([string]$Options.wave)
    $audio = [VoiceReview.ReviewAudio]::new($inputWave)
    $audio.Dispose()
    $root = [IO.Path]::GetFullPath($paths.Root)
    $work = Join-Path $root ('job-' + [Guid]::NewGuid().ToString('N'))
    [void][IO.Directory]::CreateDirectory($work)
    try {
        # Upstream Windows CLI accepts narrow input paths. Relative ASCII names work
        # with non-ASCII source files, Windows profiles and install directories.
        foreach ($pair in @(@($paths.Model,'model.bin'),@($inputWave,'input.wav'))) {
            $link = Join-Path $work $pair[1]
            try { [void](New-Item -ItemType HardLink -Path $link -Target $pair[0] -ErrorAction Stop) }
            catch { [IO.File]::Copy($pair[0],$link) }
        }
        $threads = [Math]::Min(6,[Math]::Max(1,[Environment]::ProcessorCount-1))
        $start = [Diagnostics.ProcessStartInfo]::new()
        $start.FileName = $cli
        $start.WorkingDirectory = $work
        $start.Arguments = "-m model.bin -f input.wav -l $language -t $threads -otxt -of transcript -np"
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        $start.RedirectStandardError = $true
        $start.RedirectStandardOutput = $true
        $proc = [Diagnostics.Process]::Start($start)
        try {
            $stderr = $proc.StandardError.ReadToEndAsync()
            $stdout = $proc.StandardOutput.ReadToEndAsync()
            $proc.WaitForExit()
            [void]$stderr.GetAwaiter().GetResult()
            [void]$stdout.GetAwaiter().GetResult()
            $txt = Join-Path $work 'transcript.txt'
            if ($proc.ExitCode -ne 0 -or ![IO.File]::Exists($txt)) { throw ('本地转写进程失败，退出码 ' + $proc.ExitCode) }
            return [IO.File]::ReadAllText($txt,[Text.Encoding]::UTF8).Trim()
        } finally { $proc.Dispose() }
    } finally {
        if ([IO.Directory]::Exists($work) -and [IO.Path]::GetDirectoryName($work) -eq $root) { [IO.Directory]::Delete($work,$true) }
    }
}
