# Builds FearHungerPSPConverter.exe with the C# compiler that is part of Windows.
# Build the engine first, WITHOUT game art in engine/xmb: its EBOOT.PBP is put inside the app.
param([string]$Eboot = "$PSScriptRoot\..\engine\EBOOT.PBP",
      [string]$Crash = "$PSScriptRoot\..\engine\crash\crash.prx",
      [string]$Script = "$PSScriptRoot\..\tools\convert_fh.py")
foreach ($f in $Eboot, $Crash, $Script) { if (-not (Test-Path $f)) { Write-Host "Missing: $f"; exit 1 } }
$csc = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
& $csc /nologo /target:winexe /optimize+ "/out:$PSScriptRoot\FearHungerPSPConverter.exe" "/win32icon:$PSScriptRoot\app.ico" `
    /r:System.Windows.Forms.dll /r:System.Drawing.dll "/resource:$((Resolve-Path $Script).Path),convert_fh.py" `
    "/resource:$((Resolve-Path $Eboot).Path),EBOOT.PBP" "/resource:$((Resolve-Path $Crash).Path),crash.prx" "$PSScriptRoot\Converter.cs"
exit $LASTEXITCODE
