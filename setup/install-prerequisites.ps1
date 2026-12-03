$ErrorActionPreference = 'Stop'
# Three cases, all from paths the setup found itself (no user strings in this script):
#  - DEFJAM_SETUP_VS_MODIFY: Visual Studio or its Build Tools are installed but lack a part the
#    build needs (CMake and Ninja are the usual gap); the Visual Studio Installer adds it there.
#    With DEFJAM_SETUP_VS_FULL the C++ compiler and a Windows SDK are added as well (an installation
#    without the C++ tools), after a repair when DEFJAM_SETUP_VS_REPAIR says it is unfinished.
#  - otherwise: a fresh Build Tools install from the downloaded bootstrapper.
# Authenticode is checked before requesting elevation either way.
# Every failure is written to standard output as one "ERROR: ..." line before exit 1: the setup
# log keeps this script's output, and a player's log once held only "Stage failed with exit 1".
# The Visual Studio Installer's own error lines follow it ("VS LOG ..."): a player's exit code 1
# said nothing, and the cause was only in the dd_*.log files on their PC.
function Assert-Microsoft($path) {
    $signature = Get-AuthenticodeSignature -LiteralPath $path
    if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'O=Microsoft Corporation') {
        throw 'Microsoft Build Tools publisher verification failed'
    }
}
# What the Visual Studio Installer's exit codes mean for a player.
function Explain-Exit($code) {
    switch ($code) {
        1602 { 'the installation was cancelled (in the installer window or at the Windows administrator prompt)' }
        1618 { 'another installation is running; wait for it to finish (or restart Windows) and try again' }
        5007 { 'the installation is blocked on this PC (a company policy or security software)' }
        8006 { 'Visual Studio or another installer is running; close it and try again' }
        default { "the Visual Studio Installer stopped with code $code; its own logs are the dd_*.log files in %TEMP%" }
    }
}
# The error lines of the installer logs written since this script started, newest files last.
function Write-InstallerErrors($since) {
    try {
        $logs = Get-ChildItem -LiteralPath $env:TEMP -Filter 'dd_*.log' -File -ErrorAction Stop |
            Where-Object { $_.LastWriteTime -ge $since } | Sort-Object LastWriteTime | Select-Object -Last 4
        foreach ($log in $logs) {
            $lines = Select-String -LiteralPath $log.FullName -Pattern 'error|failed|fatal|exception|0x8' -ErrorAction Stop |
                Where-Object { $_.Line -notmatch 'errorlevel|ErrorReporting|Error Reporting|: 0x0+\b' } | Select-Object -Last 12
            foreach ($line in $lines) {
                $text = $line.Line.Trim()
                if ($text.Length -gt 400) { $text = $text.Substring(0, 400) }
                Write-Output "VS LOG $($log.Name): $text"
            }
        }
        if (-not $logs) { Write-Output 'VS LOG: no dd_*.log written in %TEMP% during this attempt' }
    } catch {
        Write-Output "VS LOG: could not read the installer logs: $($_.Exception.Message)"
    }
}
function Invoke-Installer($path, $arguments) {
    $process = Start-Process -FilePath $path -ArgumentList $arguments -Verb RunAs -WindowStyle Hidden -Wait -PassThru
    return $process.ExitCode
}
$started = (Get-Date).AddSeconds(-5)
try {
    $components = '--add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --add Microsoft.VisualStudio.Component.VC.CMake.Project'
    if ($env:DEFJAM_SETUP_VS_MODIFY) {
        $installer = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\setup.exe'
        Assert-Microsoft $installer
        $path = "`"$($env:DEFJAM_SETUP_VS_MODIFY)`""
        if ($env:DEFJAM_SETUP_VS_FULL) {
            $components += ' --add Microsoft.VisualStudio.Component.Windows11SDK.22621'
        }
        if ($env:DEFJAM_SETUP_VS_REPAIR) {
            $code = Invoke-Installer $installer "repair --installPath $path --passive --norestart"
            Write-Output "Visual Studio repair exit code: $code"
            # A repair that fails is not the end: the modify below may still finish the installation.
        }
        $code = Invoke-Installer $installer "modify --installPath $path $components --passive --norestart"
    } else {
        Assert-Microsoft $env:DEFJAM_SETUP_BOOTSTRAPPER
        $arguments = '--passive --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --add Microsoft.VisualStudio.Component.VC.CMake.Project'
        $code = Invoke-Installer $env:DEFJAM_SETUP_BOOTSTRAPPER $arguments
    }
    Write-Output "Build Tools installer exit code: $code"
    if ($code -eq 3010) { Write-Output 'REBOOT_REQUIRED'; exit 0 }
    if ($code -ne 0) {
        Write-Output "ERROR: Build Tools installation failed: $(Explain-Exit $code)"
        Write-InstallerErrors $started
        exit 1
    }
} catch {
    $message = $_.Exception.Message
    if ($_.Exception -is [System.ComponentModel.Win32Exception] -and $_.Exception.NativeErrorCode -eq 1223) {
        $message = 'the Windows administrator prompt was declined; run setup again and choose Yes'
    } elseif ($message -match 'canceled by the user|cancelled by the user') {
        $message = 'the Windows administrator prompt was declined; run setup again and choose Yes'
    }
    Write-Output "ERROR: Build Tools installation failed: $message"
    exit 1
}
