function Get-CloudProvider([string]$Name) {
    switch ($Name) {
        'openai' { return 'OpenAI' }
        'deepseek' { return 'DeepSeek' }
        default { throw '未知的云端语音转写服务。' }
    }
}

function Read-CloudProgress([string]$Path,[string]$WavePath,[long]$Total,[string]$Provider,[string[]]$Keywords) {
    $hash = [Security.Cryptography.SHA256]::Create()
    $file = [IO.File]::OpenRead($WavePath)
    try { $fingerprint = [BitConverter]::ToString($hash.ComputeHash($file)).Replace('-','') }
    finally { $hash.Dispose(); $file.Dispose() }
    $progress = @{schema='deepseek-asr/pcm16k/110s/v1'; sha256=$fingerprint; parts=[Collections.Generic.List[string]]::new()}
    if ($Provider -eq 'OpenAI') {
        $progress.schema = 'openai-asr/gpt-transcribe/pcm16k/110s/v1'
        # A different glossary must not reuse text transcribed under older hints.
        $hash = [Security.Cryptography.SHA256]::Create()
        try {
            $data = [Text.Encoding]::UTF8.GetBytes(($Keywords -join [char]10))
            $progress.hints = [BitConverter]::ToString($hash.ComputeHash($data)).Replace('-','')
        } finally { $hash.Dispose() }
    }
    if ([IO.File]::Exists($Path)) {
        try {
            $previous = [IO.File]::ReadAllText($Path,[Text.Encoding]::UTF8) | ConvertFrom-Json
            if ($previous.schema -ne $progress.schema -or !$previous.sha256 -or $previous.parts -isnot [array]) { throw 'schema' }
            if ($previous.sha256 -eq $fingerprint -and $previous.hints -eq $progress.hints) {
                if ($previous.parts.Count -gt [Math]::Ceiling($Total / 1760000.0)) { throw 'excess chunks' }
                foreach ($part in $previous.parts) {
                    if ($part -isnot [string]) { throw 'invalid text' }
                    $progress.parts.Add($part)
                }
            }
        } catch { throw "无法读取云转写检查点。为避免重复计费，已暂停提交；请检查文件 $Path" }
    }
    return $progress
}

function Write-CloudProgress([string]$Path,$ProgressData) {
    $staged = $Path + '.' + [Guid]::NewGuid().ToString('N') + '.tmp'
    try {
        $json = ConvertTo-Json -InputObject $ProgressData -Depth 4 -Compress
        $bytes = [Text.Encoding]::UTF8.GetBytes($json)
        $file = [IO.File]::Open($staged,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
        try { $file.Write($bytes,0,$bytes.Length); $file.Flush($true) } finally { $file.Dispose() }
        if ([IO.File]::Exists($Path)) { [IO.File]::Replace($staged,$Path,[Management.Automation.Language.NullString]::Value) }
        else { [IO.File]::Move($staged,$Path) }
    } finally { if ([IO.File]::Exists($staged)) { [IO.File]::Delete($staged) } }
}

function Invoke-CloudText {
    param([string]$Provider, [string]$Wave, [string]$Key, [Net.Http.HttpClient]$Client,
          [string]$Checkpoint, [string[]]$Keywords, [scriptblock]$Delay = {param($n) Start-Sleep -Seconds $n})
    $Provider = Get-CloudProvider $Provider
    $url = 'https://api.deepseek.com/v1/tools/asr'
    if ($Provider -eq 'OpenAI') {
        $url = 'https://api.openai.com/v1/audio/transcriptions'
        foreach ($term in $Keywords) {
            if ([string]::IsNullOrWhiteSpace($term) -or $term -match '[<>\r\n]') {
                throw 'OpenAI 术语必须是单行文字，请移除空条目、尖括号或换行。'
            }
        }
    }
    $transcript = [Collections.Generic.List[string]]::new()
    $audio = [VoiceReview.ReviewAudio]::new($Wave)
    $lock = $null
    try {
        $position = 0
        if ($Checkpoint) {
            if (![IO.Path]::IsPathRooted($Checkpoint)) { throw '检查点必须使用绝对路径。' }
            $Checkpoint = [IO.Path]::GetFullPath($Checkpoint)
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Checkpoint))
            try { $lock=[IO.FileStream]::new(($Checkpoint + '.lock'),[IO.FileMode]::OpenOrCreate,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None,4096,[IO.FileOptions]::DeleteOnClose) }
            catch { throw '无法独占云转写检查点，请检查目录权限或等待同一任务完成。' }
            $progressData = Read-CloudProgress $Checkpoint $Wave $audio.Samples $Provider $Keywords
        }
        while ($null -ne ($chunk = $audio.NextChunk())) {
            if ($Checkpoint -and $position -lt $progressData.parts.Count) {
                $part = $progressData.parts[$position++]
                if ($part) { $transcript.Add($part) }
                continue
            }
            for ($attempt = 1; $attempt -le 3; $attempt++) {
                $request = [Net.Http.HttpRequestMessage]::new([Net.Http.HttpMethod]::Post, $url)
                $response = $null
                try {
                    $request.Headers.Authorization = [Net.Http.Headers.AuthenticationHeaderValue]::new('Bearer', $Key)
                    $request.Content = [Net.Http.MultipartFormDataContent]::new()
                    $file = [Net.Http.ByteArrayContent]::new($chunk)
                    $file.Headers.ContentType = [Net.Http.Headers.MediaTypeHeaderValue]::new('audio/wav')
                    $request.Content.Add($file, 'file', 'speech.wav')
                    if ($Provider -eq 'OpenAI') {
                        $request.Content.Add([Net.Http.StringContent]::new('gpt-transcribe'), 'model')
                        foreach ($term in $Keywords) {
                            $request.Content.Add([Net.Http.StringContent]::new($term, [Text.Encoding]::UTF8), 'keywords[]')
                        }
                    }
                    try { $response = $Client.SendAsync($request).GetAwaiter().GetResult() }
                    catch { throw '网络中断或请求超时。可手动重试；已提交的音频可能重复计费。' }
                    $status = [int]$response.StatusCode
                    if ($response.IsSuccessStatusCode) {
                        try { $payload = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult() | ConvertFrom-Json }
                        catch { throw "$Provider 返回了无法解析的转写结果。" }
                        if ($payload.text -isnot [string]) { throw "$Provider 返回的结果缺少文字字段。" }
                        $part = $payload.text.Trim()
                        if ($part) { $transcript.Add($part) }
                        if ($Checkpoint) {
                            $progressData.parts.Add($part)
                            Write-CloudProgress $Checkpoint $progressData
                            $position++
                        }
                        break
                    }
                    if ($Provider -eq 'OpenAI') {
                        if ($status -in 403,404) { throw "OpenAI 项目无法访问 gpt-transcribe（HTTP $status），请检查模型权限和密钥权限。" }
                        if ($status -eq 429) {
                            $detail = $null
                            try { $detail = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult() | ConvertFrom-Json }
                            catch { $detail = $null }
                            if ($detail.error.code -in 'insufficient_quota','billing_hard_limit_reached' -or $detail.error.type -eq 'insufficient_quota') {
                                throw 'OpenAI API 额度不足（HTTP 429），请在所属组织的 Billing 查看余额和额度。'
                            }
                        }
                    }
                    if ($status -in 429,503 -and $attempt -lt 3) {
                        $seconds = $attempt * 2
                        $after = $response.Headers.RetryAfter
                        if ($after -and $after.Delta) { $seconds = [Math]::Max($seconds, $after.Delta.TotalSeconds) }
                        elseif ($after -and $after.Date) { $seconds = [Math]::Max($seconds, ($after.Date - [DateTimeOffset]::UtcNow).TotalSeconds) }
                        if ($seconds -le 30) { & $Delay ([int][Math]::Ceiling($seconds)); continue }
                    }
                    if ($status -in 401,403) { throw "$Provider 拒绝凭据（HTTP $status），请检查或重新设置 API Key。" }
                    if ($status -in 408,504) { throw "$Provider 超时（HTTP $status）。手动重试可能重复计费。" }
                    if ($status -eq 429) { throw "$Provider 已达到请求速率上限（HTTP 429），请稍后重试。" }
                    throw "$Provider 转写失败（HTTP $status）。"
                } finally {
                    if ($null -ne $response) { $response.Dispose() }
                    $request.Dispose()
                }
            }
        }
        return [string]::Join([char]10, $transcript)
    } finally { $audio.Dispose(); if ($null -ne $lock) { $lock.Dispose() } }
}

function Set-ReviewKey($Options) {
    $provider = if ($null -eq $Options.provider) { 'DeepSeek' } else { Get-CloudProvider $Options.provider }
    if ($Options.input -eq 'stdin') {
        if (![Console]::IsInputRedirected) { throw '需要通过标准输入管道传入密钥。' }
        $key = [Console]::ReadLine()
    } else {
        Add-Type -AssemblyName System.Windows.Forms
        Add-Type -AssemblyName System.Drawing
        [Windows.Forms.Application]::EnableVisualStyles()
        $stored = [VoiceReview.Credentials]::Has($provider)
        $form = [Windows.Forms.Form]::new()
        try {
            $form.Text = "$provider API Key"
            $form.TopMost = $true
            $form.FormBorderStyle = 'FixedDialog'
            $form.StartPosition = 'CenterScreen'
            $form.MaximizeBox = $false
            $form.MinimizeBox = $false
            $form.Font = [Drawing.Font]::new('Microsoft YaHei UI',9)
            $form.ClientSize = [Drawing.Size]::new(424,154)
            $label = [Windows.Forms.Label]::new()
            $label.Text = if ($stored) { "$provider 密钥已保存，输入新密钥可更换。" }
                          else { "$provider 尚未设置密钥，请粘贴 API Key。" }
            $label.SetBounds(16,14,392,23)
            $box = [Windows.Forms.TextBox]::new()
            $box.UseSystemPasswordChar = $true
            $box.SetBounds(16,42,392,26)
            $hint = [Windows.Forms.Label]::new()
            $hint.Text = '仅保存在当前用户的 Windows 凭据管理器中。'
            $hint.SetBounds(16,76,392,22)
            $save = [Windows.Forms.Button]::new()
            $save.Text = if ($stored) { '保存新密钥' } else { '保存' }
            $save.SetBounds(217,108,100,30)
            $save.Enabled = $false
            $box.Add_TextChanged({ $save.Enabled = ![string]::IsNullOrWhiteSpace($box.Text) })
            $save.DialogResult = 'OK'
            $cancel = [Windows.Forms.Button]::new()
            $cancel.Text = '取消'
            $cancel.SetBounds(326,108,82,30)
            $cancel.DialogResult = 'Cancel'
            $form.AcceptButton = $save
            $form.CancelButton = $cancel
            $form.Controls.AddRange(@($label,$box,$hint,$save,$cancel))
            $form.ActiveControl = $box
            if ($stored) { [VoiceReview.KeyPrompt]::ShowSavedHint($box.Handle) }
            if ($form.ShowDialog() -ne 'OK') { throw '已取消设置密钥。' }
            $key = $box.Text.Trim()
        } finally { $form.Dispose() }
    }
    [VoiceReview.Credentials]::Set($provider, $key)
}
