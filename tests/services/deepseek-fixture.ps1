param([string]$Wave,[string]$Statuses,[string]$Directory,[string]$Checkpoint,[string]$SecondWave)
$ErrorActionPreference='Stop'
$services=Join-Path $PSScriptRoot '../../src/services'
Add-Type -Path (Join-Path $services 'ReviewAudio.cs')
Add-Type -AssemblyName System.Net.Http
. (Join-Path $services 'DeepSeek.ps1')
. (Join-Path $services 'Transcription.ps1')
Add-Type -ReferencedAssemblies 'System.Net.Http' -TypeDefinition @'
using System;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Threading;
using System.Threading.Tasks;
using System.Linq;
public sealed class TestAsrHttp : HttpMessageHandler {
    public string Directory;
    public int[] Codes;
    public int Calls;
    protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage req, CancellationToken t) {
        if (req.RequestUri.AbsoluteUri != "https://api.deepseek.com/v1/tools/asr" ||
            req.Method != HttpMethod.Post || req.Headers.Authorization.ToString() != "Bearer fixture")
            throw new Exception("Unexpected API request.");
        var content = ((MultipartFormDataContent)req.Content).Single();
        if (content.Headers.ContentDisposition.Name.Trim('"') != "file" ||
            content.Headers.ContentType.MediaType != "audio/wav") throw new Exception("Wrong multipart field.");
        File.WriteAllBytes(Path.Combine(Directory, Calls + ".wav"), content.ReadAsByteArrayAsync().Result);
        int status = Codes[Calls++];
        var res = new HttpResponseMessage((HttpStatusCode)status);
        string text = status == 201 ? "" : "part" + Calls;
        res.Content = new StringContent("{\"text\":\"" + text + "\",\"duration_ms\":1,\"request_id\":\"fixture\"}");
        return Task.FromResult(res);
    }
}
'@
$handler=[TestAsrHttp]::new()
$handler.Directory=$Directory
$handler.Codes=[int[]]$Statuses.Split(',')
$client=[Net.Http.HttpClient]::new($handler)
try {
    $opts=if ($SecondWave) { @{waves=@($Wave,$SecondWave)} } else { @{wave=$Wave} }
    $waves=@(Get-TranscriptionWaves $opts)
    $t=Invoke-OrderedTranscription $waves $Checkpoint {param($path,$part)
        Invoke-DeepSeekText -Wave $path -Key 'fixture' -Client $client -Checkpoint $part -Delay {param($seconds)}
    }
    @{ok=$true;text=$t;calls=$handler.Calls} | ConvertTo-Json -Compress
} catch {
    @{ok=$false;error=$_.Exception.Message;calls=$handler.Calls} | ConvertTo-Json -Compress
} finally { $client.Dispose() }
