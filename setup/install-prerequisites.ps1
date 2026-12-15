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
# What the Visual Studio Installer's exit codes mean for a player: Microsoft's documented codes
# (learn.microsoft.com, "Use command-line parameters to install Visual Studio", Error codes), plus
# 5001, which Microsoft does not document (a player hit it on 2026-12-03, ticket #283).
function Explain-Exit($code) {
    $retry = 'restart Windows and run setup again; if it fails again, open the Visual Studio Installer from the Start menu, let it update or repair, then run setup again'
    $logs = 'the Visual Studio Installer''s own logs are the dd_*.log files in %TEMP%'
    switch ($code) {
        740 { 'the installer needs administrator rights; run setup again and choose Yes at the Windows prompt' }
        1001 { 'the Visual Studio Installer is already running; close it (or restart Windows) and try again' }
        1003 { 'Visual Studio is in use; close it and try again' }
        1602 { 'the installation was cancelled (in the installer window or at the Windows administrator prompt)' }
        1618 { 'another installation is running; wait for it to finish (or restart Windows) and try again' }
        5001 { "the Visual Studio Installer hit an internal error (code 5001); $retry. Still failing: $logs" }
        5003 { 'the installer could not be downloaded; check your internet connection (and that no firewall or antivirus blocks Microsoft downloads) and try again' }
        5004 { 'the installation was cancelled' }
        5007 { 'the installation is blocked on this PC (a company policy or security software)' }
        8002 { 'the installer''s download check failed; check your internet connection and free space on drive C: and try again' }
        8004 { 'the install folder could not be used; free some space on drive C: (at least 10 GB) and try again' }
        8005 { 'the downloaded installer files did not verify; check your internet connection and try again' }
        8006 { 'Visual Studio or another installer is running; close it and try again' }
        8010 { 'this Windows version is too old for the Build Tools; Windows 10 or 11 is needed' }
        # 0x80070070, ERROR_DISK_FULL: the installer's own space check (ticket #333)
        -2147024784 { 'drive C: is full; free up at least 10 GB on drive C: (the C++ tools install there even when the game goes to another drive) and try again' }
        -1073720687 { 'the installer could not reach Microsoft''s servers; check your internet connection (and that no firewall or antivirus blocks it) and try again' }
        -1073741510 { 'the installer was closed before it finished (by you or by security software); run setup again' }
        default { "the Visual Studio Installer stopped with code $code; $retry. Still failing: $logs" }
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
    } elseif ($message -match 'canceled by the user|cancelled by the user' -or
              $message.Contains((New-Object System.ComponentModel.Win32Exception 1223).Message.TrimEnd('.'))) {
        # Start-Process wraps the code in a plain exception whose text is in Windows' own language
        $message = 'the Windows administrator prompt was declined; run setup again and choose Yes'
    }
    Write-Output "ERROR: Build Tools installation failed: $message"
    exit 1
}
