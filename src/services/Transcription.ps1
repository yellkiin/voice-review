function Get-TranscriptionWaves($Options) {
    if ($null -ne $Options.waves -and $null -ne $Options.wave) { throw 'wave 与 waves 只能提供一项。' }
    if ($null -ne $Options.waves -and $Options.waves -isnot [array]) { throw 'waves 必须是按录音顺序排列的路径数组。' }
    $paths=if ($null -ne $Options.waves) { $Options.waves } else { $Options.wave }
    if (!$paths) { throw '缺少 wave 或 waves。' }
    foreach ($wave in $paths) {
        if ($wave -isnot [string] -or ![IO.Path]::IsPathRooted($wave)) { throw '录音分卷必须为绝对路径。' }
        # Check all files before sending even the first volume to a paid provider.
        $audio=[VoiceReview.ReviewAudio]::new($wave)
        $audio.Dispose()
        $wave
    }
}

function Invoke-OrderedTranscription([string[]]$WavePaths,[string]$Checkpoint,[scriptblock]$Recognize) {
    $parts=[Collections.Generic.List[string]]::new()
    for ($i=0; $i -lt $WavePaths.Length; $i++) {
        $partPath=$Checkpoint
        if ($Checkpoint -and $WavePaths.Length -gt 1) { $partPath=$Checkpoint+'.part-'+$i }
        $value=& $Recognize $WavePaths[$i] $partPath
        if (![string]::IsNullOrWhiteSpace($value)) { $parts.Add($value) }
    }
    return [string]::Join([char]10,$parts)
}
