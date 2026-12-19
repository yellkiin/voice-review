param([Parameter(Mandatory)][string]$Wave, [Parameter(Mandatory)][string]$Checkpoint)
$ErrorActionPreference = 'Stop'
$services = Join-Path $PSScriptRoot '../../src/services'
Add-Type -AssemblyName System.Net.Http
Add-Type -Path (Join-Path $services 'ReviewAudio.cs')
Add-Type -Path (Join-Path $services 'Credentials.cs')
. (Join-Path $services 'CloudTranscription.ps1')
Add-Type -ReferencedAssemblies 'System.Net.Http' -TypeDefinition @'
using System;
using System.Net;
using System.Net.Http;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
public sealed class OpenAIStub : HttpMessageHandler {
    public List<int> Lengths = new List<int>();
    public Queue<int> Responses = new Queue<int>();
    public string[] Keywords;
    public string Message;
    protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage req, CancellationToken t) {
        if (req.RequestUri.AbsoluteUri != "https://api.openai.com/v1/audio/transcriptions" ||
            req.Method != HttpMethod.Post || req.Headers.Authorization.ToString() != "Bearer fixture")
            throw new Exception("Unexpected OpenAI endpoint or authorization");
        var form = (MultipartFormDataContent)req.Content;
        var file = form.Single(p => p.Headers.ContentDisposition.Name.Trim('"') == "file");
        var model = form.Single(p => p.Headers.ContentDisposition.Name.Trim('"') == "model");
        var hints = form.Where(p => p.Headers.ContentDisposition.Name.Trim('"') == "keywords[]")
                        .Select(p => p.ReadAsStringAsync().Result).ToArray();
        if (file.Headers.ContentType.MediaType != "audio/wav" ||
            file.Headers.ContentDisposition.FileName.Trim('"') != "speech.wav" ||
            model.ReadAsStringAsync().Result != "gpt-transcribe" ||
            form.Count() != Keywords.Length + 2 || !hints.SequenceEqual(Keywords))
            throw new Exception("Wrong multipart fields");
        Lengths.Add(file.ReadAsByteArrayAsync().Result.Length);
        int status = Responses.Dequeue();
        var result = new HttpResponseMessage((HttpStatusCode)status);
        result.Content = new StringContent(status == 200
            ? "{\"text\":\"part" + Lengths.Count + "\",\"languages\":[{\"code\":\"zh\"}]}"
            : "{\"error\":{\"code\":\"" + Message + "\",\"message\":\"never copy secret text\"}}");
        return Task.FromResult(result);
    }
}
'@
if ([VoiceReview.Credentials]::TargetFor('openai') -ne 'VoiceReview/OpenAI-ASR' -or
    [VoiceReview.Credentials]::TargetFor('deepseek') -ne 'VoiceReview/DeepSeek-ASR') {
    throw 'The providers must have independent Windows credential targets'
}
$stub = [OpenAIStub]::new()
$client = [Net.Http.HttpClient]::new($stub)
function Send-Sample {
    Invoke-CloudText -Provider openai -Wave $Wave -Key fixture -Client $client -Checkpoint $Checkpoint -Keywords $stub.Keywords -Delay {param($n)}
}
function Expect-Failure([string]$ShouldContain) {
    try { $null = Send-Sample } catch {
        if ($_.Exception.Message -notlike "*$ShouldContain*" -or $_.Exception.Message.Contains('secret')) { throw }
        return
    }
    throw "Missing error: $ShouldContain"
}
try {
    $stub.Keywords = [string[]]@('MATLAB', '矩阵')
    $stub.Responses.Enqueue(200)
    $stub.Responses.Enqueue(504)
    Expect-Failure '504'
    $stub.Responses.Enqueue(200)
    if ((Send-Sample) -ne ("part1" + [char]10 + "part3") -or ($stub.Lengths -join ',') -ne '3520044,46,46') {
        throw 'A resumed upload must only send the unconfirmed part'
    }
    $progress = Get-Content -Raw -Encoding UTF8 -LiteralPath $Checkpoint | ConvertFrom-Json
    if ($progress.schema -notlike 'openai*') { throw 'Provider not isolated in checkpoint' }
    $stub.Keywords = [string[]]@()
    $stub.Message = 'insufficient_quota'
    $stub.Responses.Enqueue(429)
    Expect-Failure '额度'
    if ($stub.Lengths.Count -ne 4 -or $stub.Lengths[3] -ne 3520044) { throw 'Changed hints did not invalidate the old segment' }
    foreach ($code in 401,403,404) {
        $stub.Responses.Enqueue($code)
        Expect-Failure "$code"
    }
    $stub.Keywords = [string[]]@('bad<term')
    Expect-Failure '术语'
    if ($stub.Lengths.Count -ne 7) { throw 'Unexpected duplicate charge or invalid hints reached transport' }
    'PASS OpenAI multipart, credentials, hints, checkpoint isolation, resume, quota and permissions'
} finally { $client.Dispose() }
