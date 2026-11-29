param([Parameter(Mandatory)][string]$Wave,
      [string]$Text='请在实验报告中补充温度和时间。这里需要说明测量的方法和实验的温度。')
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Speech
$synth=[System.Speech.Synthesis.SpeechSynthesizer]::new()
try {
    $voices=@($synth.GetInstalledVoices() | Where-Object {$_.Enabled -and $_.VoiceInfo.Culture.Name -eq 'zh-CN'})
    if (!$voices.Count) { exit 3 }
    $synth.SelectVoice($voices[0].VoiceInfo.Name)
    $format=[System.Speech.AudioFormat.SpeechAudioFormatInfo]::new(16000,'Sixteen','Mono')
    $synth.SetOutputToWaveFile($Wave,$format)
    $synth.Speak($Text)
} finally { $synth.Dispose() }
