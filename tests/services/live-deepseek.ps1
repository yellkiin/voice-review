# Optional live test. Only a locally synthesized phrase is sent to the official endpoint.
$ErrorActionPreference='Stop'
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$work=Join-Path ([IO.Path]::GetTempPath()) ('VoiceReview-ASR-'+[Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($work)
$wave=Join-Path $work 'sample.wav'
$client=$null; $secret=$null
try {
    Add-Type -AssemblyName System.Speech
    Add-Type -AssemblyName System.Net.Http
    Add-Type -Path (Join-Path $root 'src/services/ReviewAudio.cs')
    . (Join-Path $root 'src/services/DeepSeek.ps1')
    $speaker=[Speech.Synthesis.SpeechSynthesizer]::new()
    try {
        $voice=$speaker.GetInstalledVoices() | Where-Object {$_.Enabled -and $_.VoiceInfo.Culture.Name -like 'zh-*'} | Select-Object -First 1
        if(!$voice){throw 'A Chinese system voice is required.'}
        $speaker.SelectVoice($voice.VoiceInfo.Name)
        $format=[Speech.AudioFormat.SpeechAudioFormatInfo]::new(16000,[Speech.AudioFormat.AudioBitsPerSample]::Sixteen,[Speech.AudioFormat.AudioChannel]::Mono)
        $speaker.SetOutputToWaveFile($wave,$format)
        $speaker.Speak('请补充实验温度和测量时间。')
    } finally {$speaker.Dispose()}
    $reader=[VoiceReview.ReviewAudio]::new($wave)
    try {Write-Output ('Synthetic input: {0} samples, {1:F2} seconds.' -f $reader.Samples,($reader.Samples/16000))} finally {$reader.Dispose()}
    $secret=Read-Host 'DeepSeek API key (masked, one request, not saved)' -AsSecureString
    $bstr=[Runtime.InteropServices.Marshal]::SecureStringToBSTR($secret)
    try {
        [Net.ServicePointManager]::SecurityProtocol=[Net.SecurityProtocolType]::Tls12
        $client=[Net.Http.HttpClient]::new()
        $client.Timeout=[TimeSpan]::FromSeconds(35)
        $value=[Runtime.InteropServices.Marshal]::PtrToStringBSTR($bstr)
        $transcript=Invoke-DeepSeekText -Wave $wave -Key $value -Client $client
        $value=$null
        $found=@('实验','温度','时间') | Where-Object { $transcript.Contains($_) }
        Write-Output ('Recognized: '+$transcript)
        if(@($found).Count -lt 2){throw 'The transcript did not match the synthesized phrase.'}
        Write-Output 'PASS: live DeepSeek Chinese speech recognition.'
    } finally {[Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr)}
} finally {
    if($client){$client.Dispose()}
    if($secret){$secret.Dispose()}
    if([IO.File]::Exists($wave)){[IO.File]::Delete($wave)}
    if([IO.Directory]::Exists($work)){[IO.Directory]::Delete($work)}
}
