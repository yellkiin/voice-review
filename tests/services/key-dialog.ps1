param([string]$Root = (Join-Path $PSScriptRoot '../..'), [string]$Preview)
# Run with Windows PowerShell -STA. Only random test targets are used, never the user's slots.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
$prefix = 'VoiceReviewTest-' + [Guid]::NewGuid().ToString('N') + '/'
$source = [IO.File]::ReadAllText((Join-Path $Root 'src/services/Credentials.cs'))
Add-Type -TypeDefinition ($source.Replace('VoiceReview/', $prefix).Replace('Persist=2','Persist=1'))
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class PromptProbe {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    static extern IntPtr SendMessageW(IntPtr h, int msg, StringBuilder buf, int size);
    public static string Cue(IntPtr h) {
        var buf = new StringBuilder(64);
        SendMessageW(h, 0x1502, buf, buf.Capacity);
        return buf.ToString();
    }
    [DllImport("advapi32.dll", CharSet=CharSet.Unicode)]
    public static extern bool CredDeleteW(string name, int type, int flags);
}
'@
. (Join-Path $Root 'src/services/CloudTranscription.ps1')

function Test-Prompt([string]$Name, [bool]$Stored, [string]$ReplaceWith = '') {
    $result = @{ error = ''; checked = $false }
    $timer = [Windows.Forms.Timer]::new()
    $timer.Interval = 80
    $timer.Add_Tick({
        $dialog = [Windows.Forms.Application]::OpenForms[0]
        if (!$dialog) { return }
        $timer.Stop()
        try {
            $inputBox = @($dialog.Controls | Where-Object { $_ -is [Windows.Forms.TextBox] })[0]
            $cue = [PromptProbe]::Cue($inputBox.Handle)
            if ($Stored -and $cue -notmatch '^[●•*]{6,}$') { throw 'Saved key has no masked hint' }
            if (!$Stored -and $cue -match '[●•*]') { throw 'Unsaved provider appeared configured' }
            if (!$inputBox.UseSystemPasswordChar -or $inputBox.TextLength) { throw 'Secret in editable field' }
            if ($dialog.AcceptButton.Enabled) { throw 'Empty input could overwrite a saved key' }
            if ($Preview -and $Stored -and !$ReplaceWith -and $Name -eq 'OpenAI') {
                $image = [Drawing.Bitmap]::new($dialog.Width, $dialog.Height)
                try {
                    $dialog.DrawToBitmap($image, [Drawing.Rectangle]::new([Drawing.Point]::Empty, $dialog.Size))
                    $image.Save($Preview, [Drawing.Imaging.ImageFormat]::Png)
                } finally { $image.Dispose() }
            }
            $inputBox.Text = '   '
            if ($dialog.AcceptButton.Enabled) { throw 'Whitespace enabled saving' }
            $inputBox.Text = $ReplaceWith
            $result.checked = $true
            if ($ReplaceWith) {
                if (!$dialog.AcceptButton.Enabled) { throw 'Cannot save a new key' }
                $dialog.AcceptButton.PerformClick()
            } else {
                $dialog.CancelButton.PerformClick()
            }
        } catch {
            $result.error = $_.Exception.Message
            $dialog.Close()
        }
    })
    $timer.Start()
    try { Set-ReviewKey @{provider=$Name} }
    catch {
        if ($result.error) { throw $result.error }
        if ($ReplaceWith -or !$result.checked -or $_.Exception.Message -notlike '*取消*') { throw }
    } finally { $timer.Dispose() }
    if (!$result.checked) { throw 'Dialog was not inspected' }
}
$names = 'OpenAI','DeepSeek'
$targets = foreach ($name in $names) {
    $slot = [VoiceReview.Credentials]::TargetFor($name)
    if (!$slot.StartsWith($prefix)) { throw 'Credential fixture not isolated' }
    $slot
}
try {
    Test-Prompt 'OpenAI' $false 'fixture-one'
    Test-Prompt 'OpenAI' $true
    Test-Prompt 'DeepSeek' $false 'fixture-two'
    Test-Prompt 'DeepSeek' $true
    if ([VoiceReview.Credentials]::Get('OpenAI') -ne 'fixture-one') { throw 'Original key lost' }
    Test-Prompt 'OpenAI' $true 'fixture-replaced'
    if ([VoiceReview.Credentials]::Get('OpenAI') -ne 'fixture-replaced' -or
        [VoiceReview.Credentials]::Get('DeepSeek') -ne 'fixture-two') { throw 'Slot mismatch' }
    'PASS separate masked hints, empty input, cancel, replace and credential persistence'
} finally {
    foreach ($slot in $targets) { [void][PromptProbe]::CredDeleteW($slot,1,0) }
}
