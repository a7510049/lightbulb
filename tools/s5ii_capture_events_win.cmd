@echo off
setlocal DisableDelayedExpansion
set "LIGHTBULB_CAPTURE_SCRIPT=%~f0"
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -STA -Command "$text = [IO.File]::ReadAllText($env:LIGHTBULB_CAPTURE_SCRIPT); $marker = '# PowerShell payload'; & ([scriptblock]::Create($text.Substring($text.LastIndexOf($marker, [StringComparison]::Ordinal))))"
set "LIGHTBULB_CAPTURE_EXIT=%ERRORLEVEL%"
echo.
pause
exit /b %LIGHTBULB_CAPTURE_EXIT%

# PowerShell payload
$ErrorActionPreference = 'Stop'

function Write-Record {
    param($Context, [string]$Kind, [hashtable]$Fields = @{})

    $record = [ordered]@{
        source = 'tether_folder'
        kind = $Kind
        utc = [DateTimeOffset]::UtcNow.ToString('o')
        elapsed_ms = $Context.Clock.ElapsedMilliseconds
    }
    foreach ($name in $Fields.Keys) {
        $record[$name] = $Fields[$name]
    }
    $Context.Writer.WriteLine((ConvertTo-Json -InputObject $record -Compress))
}

function Get-PhotoNames {
    param([string]$Folder)

    Get-ChildItem -LiteralPath $Folder -File | Where-Object {
        $_.Extension -in '.rw2', '.jpg', '.jpeg', '.hif', '.heif'
    } | ForEach-Object { $_.Name }
}

function Watch-CaptureFolder {
    param($Context, [string]$Folder, [string]$Phase, [int]$Seconds)

    $seen = @{}
    foreach ($name in (Get-PhotoNames $Folder)) {
        $seen[$name] = $true
    }
    Write-Record $Context 'phase_start' @{phase = $Phase}
    Write-Host '現在可以操作相機。'
    $phaseClock = [Diagnostics.Stopwatch]::StartNew()
    $count = 0
    do {
        foreach ($name in (Get-PhotoNames $Folder)) {
            if ($seen.ContainsKey($name)) { continue }
            $seen[$name] = $true
            $count++
            Write-Record $Context 'host_file_seen' @{phase = $Phase; file = $name}
            Write-Host "  收到檔案 $name"
        }
        $remaining = [Math]::Max(0, [Math]::Ceiling($Seconds - $phaseClock.Elapsed.TotalSeconds))
        Write-Progress -Activity 'S5 II 拍照診斷' -Status "剩餘 $remaining 秒" -PercentComplete (100 - [int](100 * $remaining / $Seconds))
        if ($remaining -gt 0) { Start-Sleep -Milliseconds 100 }
    } while ($phaseClock.Elapsed.TotalSeconds -lt $Seconds)
    Write-Progress -Activity 'S5 II 拍照診斷' -Completed
    Write-Record $Context 'phase_end' @{phase = $Phase; files_seen = $count}
    Write-Host "這個階段共看到 $count 個新照片檔案。"
}

# Entry point
$writer = $null
$phaseId = $null
$reportPath = $null
try {
    Write-Host 'S5 II 拍照診斷'
    Write-Host '請先啟動 LUMIX Tether，確認照片會儲存到電腦。'
    Write-Host '接著選擇 Tether 實際儲存照片的資料夾。'
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    try {
        $dialog.Description = '選擇 LUMIX Tether 儲存照片的資料夾'
        $dialog.ShowNewFolderButton = $false
        if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) {
            Write-Host '已取消，沒有建立報告。'
            exit 0
        }
        $folder = $dialog.SelectedPath
    } finally {
        $dialog.Dispose()
    }

    $phases = @(
        @{id = 'idle'; title = '待機'; instruction = '讓相機保持待機，不要按快門。'},
        @{id = 'half_press'; title = '半按對焦'; instruction = '半按快門對焦，然後放開。'},
        @{id = 'single'; title = '單張拍照'; instruction = '先切到單拍，開始後按一次快門。'},
        @{id = 'burst'; title = '短連拍'; instruction = '先切到連拍，開始後按住快門拍數張。'}
    )
    $seconds = 20
    $desktop = [Environment]::GetFolderPath([Environment+SpecialFolder]::DesktopDirectory)
    if (-not [IO.Directory]::Exists($desktop)) {
        $desktop = [IO.Path]::GetDirectoryName($env:LIGHTBULB_CAPTURE_SCRIPT)
    }
    $reportPath = Join-Path $desktop ('S5II-capture-{0}.jsonl' -f (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
    $file = [IO.File]::Open($reportPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
    try {
        $writer = [IO.StreamWriter]::new($file, [Text.UTF8Encoding]::new($false))
    } catch {
        $file.Dispose()
        throw
    }
    $writer.AutoFlush = $true
    $context = @{Writer = $writer; Clock = [Diagnostics.Stopwatch]::StartNew()}
    Write-Record $context 'run_start' @{schema = 1; seconds_per_phase = $seconds}
    Write-Host "照片資料夾 $folder"
    for ($i = 0; $i -lt $phases.Count; $i++) {
        $phase = $phases[$i]
        $phaseId = $phase.id
        Write-Host ''
        Write-Host ('[{0}/4] {1}' -f ($i + 1), $phase.title)
        Write-Host $phase.instruction
        [void](Read-Host '等上一階段照片傳完後，按 Enter 開始')
        Watch-CaptureFolder $context $folder $phaseId $seconds
    }
    Write-Record $context 'run_complete'
    Write-Host ''
    Write-Host "已完成！請把這份報告傳回聊天：$reportPath"
} catch {
    if ($null -ne $writer) {
        Write-Record $context 'run_incomplete' @{phase = $phaseId; error = $_.Exception.Message}
    }
    Write-Host ("記錄未完成：" + $_.Exception.Message) -ForegroundColor Red
    if ($null -ne $reportPath) { Write-Host "報告位置 $reportPath" }
    exit 1
} finally {
    if ($null -ne $writer) { $writer.Dispose() }
}
