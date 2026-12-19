# Windows PowerShell 5.1 service interface. Request/result files use UTF-8.
# SetKey: {"provider":"openai"} or {"provider":"deepseek"} opens a password dialog.
# Omitted provider selects the original DeepSeek slot. input=stdin reads a redirected line.
# InstallLocal: {"model":"base"}; optional archivePath/modelPath import official files.
param(
    [Parameter(Mandatory)][string]$Action,
    [Parameter(Mandatory)][string]$Request,
    [Parameter(Mandatory)][string]$Result
)
$ErrorActionPreference='Stop'
$ProgressPreference='SilentlyContinue'
$utf8=[Text.UTF8Encoding]::new($false)
$services=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../src/services'))
try {
    $options = [IO.File]::ReadAllText($Request,$utf8) | ConvertFrom-Json
    if ($null -eq $options) { throw '无效的请求文件。' }
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    switch ($Action) {
        Export {
            Add-Type -Path (Join-Path $services 'ReviewAudio.cs')
            . (Join-Path $services 'Export.ps1')
            $answer = @{ok=$true;directory=(Export-Review $options)}
        }
        InstallLocal {
            . (Join-Path $services 'Whisper.ps1')
            $answer = @{ok=$true;directory=(Install-Whisper $options)}
        }
        SetKey {
            Add-Type -Path (Join-Path $services 'Credentials.cs')
            . (Join-Path $services 'CloudTranscription.ps1')
            Set-ReviewKey $options
            $answer = @{ok=$true}
        }
        Transcribe {
            Add-Type -Path (Join-Path $services 'ReviewAudio.cs')
            . (Join-Path $services 'Transcription.ps1')
            $waves=@(Get-TranscriptionWaves $options)
            if ($options.provider -eq 'local') {
                . (Join-Path $services 'Whisper.ps1')
                $text=Invoke-OrderedTranscription $waves '' {param($wave,$partPath)
                    Invoke-WhisperText @{wave=$wave;model=$options.model;language=$options.language}
                }
                $answer = @{ok=$true;text=$text}
            } elseif ($options.provider -in 'deepseek','openai') {
                Add-Type -AssemblyName System.Net.Http
                Add-Type -Path (Join-Path $services 'Credentials.cs')
                . (Join-Path $services 'CloudTranscription.ps1')
                $provider = Get-CloudProvider $options.provider
                $key = [VoiceReview.Credentials]::Get($provider)
                if (!$key) { throw "请先在「设置 → 语音转写」中配置 $provider API Key。" }
                $client = [Net.Http.HttpClient]::new()
                try {
                    $client.Timeout=[TimeSpan]::FromMinutes(10)
                    $text=Invoke-OrderedTranscription $waves $options.checkpoint {param($wave,$partPath)
                        Invoke-CloudText -Provider $provider -Wave $wave -Key $key -Client $client -Checkpoint $partPath -Keywords $options.keywords
                    }
                    $answer = @{ok=$true;text=$text}
                } finally { $client.Dispose() }
            } else { throw '未知的转写服务。' }
        }
        default { throw '未知的服务操作。' }
    }
} catch { $answer = @{ok=$false;error=$_.Exception.GetBaseException().Message} }
$json = ConvertTo-Json -InputObject $answer -Compress -Depth 5
[IO.File]::WriteAllText($Result,$json,$utf8)
if (!$answer.ok) { exit 1 }
