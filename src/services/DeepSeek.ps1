# Preserve the standalone DeepSeek entry used by existing clients.
. (Join-Path $PSScriptRoot 'CloudTranscription.ps1')
function Invoke-DeepSeekText {
    param([string]$Wave, [string]$Key, [Net.Http.HttpClient]$Client, [string]$Checkpoint, [scriptblock]$Delay)
    Invoke-CloudText -Provider deepseek @PSBoundParameters
}
