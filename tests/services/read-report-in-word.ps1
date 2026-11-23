param([Parameter(Mandatory)][string]$Report,[string]$Pdf)
$ErrorActionPreference='Stop'
$word = $null
$document = $null
try {
    $word = New-Object -ComObject Word.Application
    $word.Visible = $false
    $word.DisplayAlerts = 0
    $confirm=$false
    $readonly=$true
    $recent=$false
    $document = $word.Documents.Open([ref]$Report,[ref]$confirm,[ref]$readonly,[ref]$recent)
    $links = @()
    foreach ($hyperlink in $document.Hyperlinks) {
        $address = $hyperlink.Address
        $path = [IO.Path]::GetFullPath([IO.Path]::Combine([IO.Path]::GetDirectoryName($Report),$address))
        if (![IO.File]::Exists($path)) { throw "Missing attachment: $address" }
        $links += [IO.Path]::GetFileName($path)
    }
    if ($links.Count -eq 0) { throw 'No audio hyperlink opened in Word.' }
    if ($Pdf) { $document.ExportAsFixedFormat($Pdf,17) }
    @{word=$word.Version;compatibility=$document.CompatibilityMode;links=$links;pages=$document.ComputeStatistics(2)} | ConvertTo-Json -Compress
} finally {
    $noSave=0
    try {
        if ($document) { $document.Close([ref]$noSave); [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($document) }
    } finally {
        if ($word) { $word.Quit([ref]$noSave); [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($word) }
    }
}
