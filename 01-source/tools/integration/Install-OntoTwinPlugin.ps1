[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$ProjectPath)
$ErrorActionPreference='Stop'
$projectFile=(Resolve-Path -LiteralPath $ProjectPath).Path
if ([IO.Path]::GetExtension($projectFile) -ne '.uproject') { throw '请选择 .uproject 文件。' }
. (Join-Path $PSScriptRoot 'assert_ontotwin_project_idle.ps1')
Assert-OntoTwinProjectIdle $projectFile
$projectRoot=Split-Path -Parent $projectFile
$descriptor=Get-Content -LiteralPath $projectFile -Raw -Encoding UTF8 | ConvertFrom-Json
if ($descriptor.EngineAssociation -ne '5.6') { throw '本包验证版本为 UE 5.6；自编引擎或其他版本需要重新编译验收。' }
$packageRoot=Split-Path -Parent $PSScriptRoot
$names=@('OntoTwinSync','glTFRuntime','WebUI','OntoTwinIndustrialBehavior')
$targetRoot=Join-Path $projectRoot 'Plugins'
foreach ($name in $names) {
    $source=Join-Path $packageRoot ('Plugins/'+$name)
    if (-not (Test-Path -LiteralPath (Join-Path $source ($name+'.uplugin')))) { throw "缺少插件：$name" }
    $target=Join-Path $targetRoot $name
    if (Test-Path -LiteralPath $target) {
        $item=Get-Item -LiteralPath $target -Force
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "目标插件是目录链接，请先确定要更新母本还是独立副本：$target" }
    }
}
$configDir=Join-Path $projectRoot 'Config'
$gameIni=Join-Path $configDir 'DefaultGame.ini'
foreach ($cfgPath in @($configDir,$gameIni)) {
    if (Test-Path -LiteralPath $cfgPath) {
        $cfgItem=Get-Item -LiteralPath $cfgPath -Force
        if ($cfgItem.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "目标配置路径是目录或文件链接，停止修改：$cfgPath" }
    }
}
$backup=Join-Path $projectRoot ('Saved/OntoTwinInstallBackup/'+(Get-Date -Format 'yyyyMMdd-HHmmss')+'-'+[guid]::NewGuid().ToString('N').Substring(0,6))
New-Item -ItemType Directory -Path $backup,$targetRoot -Force | Out-Null
Copy-Item -LiteralPath $projectFile -Destination $backup
if (Test-Path -LiteralPath $gameIni -PathType Leaf) {
    Copy-Item -LiteralPath $gameIni -Destination (Join-Path $backup 'DefaultGame.ini')
}
foreach ($name in $names) {
    $target=Join-Path $targetRoot $name
    if (Test-Path -LiteralPath $target) {
        # Both paths are fixed descendants of the explicitly supplied UE project.
        $resolved=(Resolve-Path -LiteralPath $target).Path
        if (-not $resolved.StartsWith($projectRoot+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) { throw '插件路径超出目标工程，停止安装。' }
        Move-Item -LiteralPath $resolved -Destination (Join-Path $backup $name)
    }
    Copy-Item -LiteralPath (Join-Path $packageRoot ('Plugins/'+$name)) -Destination $target -Recurse
}
$plugins=@($descriptor.Plugins | Where-Object { $null -ne $_ })
foreach ($name in $names) {
    $existing=$plugins | Where-Object Name -eq $name | Select-Object -First 1
    if ($existing) { $existing.Enabled=$true } else { $plugins += [pscustomobject]@{Name=$name;Enabled=$true} }
}
$descriptor | Add-Member NoteProperty Plugins $plugins -Force
$descriptor | ConvertTo-Json -Depth 100 | Set-Content -LiteralPath $projectFile -Encoding UTF8

function Set-DefaultWebUIUnlicensedSetting([string]$IniPath) {
    $sectionName='/Script/WebUI.WebInterfaceSettings'
    $raw = if (Test-Path -LiteralPath $IniPath -PathType Leaf) { [IO.File]::ReadAllText($IniPath, [Text.Encoding]::UTF8) } else { '' }
    $nl = if ($raw.Contains("`r`n") -or $raw.Length -eq 0) { "`r`n" } else { "`n" }
    $lines = if ($raw.Length -gt 0) { @($raw -split "\r?\n", -1) } else { @() }
    $inTarget = $false
    $firstSectionIdx = -1
    $alreadyConfigured = $false
    for ($i = 0; $i -lt $lines.Count; $i++) {
        $trimmed = $lines[$i].Trim()
        if ($trimmed.Length -eq 0 -or $trimmed.StartsWith(';') -or $trimmed.StartsWith('#')) { continue }
        if ($trimmed.StartsWith('[') -and $trimmed.EndsWith(']')) {
            $sec = $trimmed.Substring(1, $trimmed.Length - 2).Trim()
            $inTarget = $sec.Equals($sectionName, [StringComparison]::OrdinalIgnoreCase)
            if ($inTarget -and $firstSectionIdx -lt 0) { $firstSectionIdx = $i }
            continue
        }
        if ($inTarget -and $trimmed.Contains('=')) {
            $eq = $trimmed.IndexOf('=')
            $k = $trimmed.Substring(0, $eq).Trim()
            $v = $trimmed.Substring($eq + 1).Trim().Trim('"')
            if ($k.Equals('bForceDisableAcceleratedPaint', [StringComparison]::OrdinalIgnoreCase)) { $alreadyConfigured = $true; break }
            if ($k.Equals('LicenseKey', [StringComparison]::OrdinalIgnoreCase) -and $v.Length -gt 0) { $alreadyConfigured = $true; break }
        }
    }
    if ($alreadyConfigured) { return }
    New-Item -ItemType Directory -Path (Split-Path -Parent $IniPath) -Force | Out-Null
    if ($firstSectionIdx -ge 0) {
        $before = $lines[0..$firstSectionIdx]
        $after = if ($firstSectionIdx + 1 -lt $lines.Count) { $lines[($firstSectionIdx + 1)..($lines.Count - 1)] } else { @() }
        $updated = (@($before) + @('bForceDisableAcceleratedPaint=True') + @($after)) -join $nl
    } elseif ($raw.Trim().Length -eq 0) {
        $updated = "[$sectionName]$nl" + "bForceDisableAcceleratedPaint=True$nl"
    } else {
        $trimmedEnd = $raw.TrimEnd("`r", "`n")
        $updated = "$trimmedEnd$nl$nl[$sectionName]$nl" + "bForceDisableAcceleratedPaint=True$nl"
    }
    [IO.File]::WriteAllText($IniPath, $updated, (New-Object Text.UTF8Encoding($false)))
}
Set-DefaultWebUIUnlicensedSetting $gameIni

Write-Host "基础插件已安装；备份：$backup" -ForegroundColor Green
Write-Host '需要人物漫游时，再执行 Tools/Install-CoreCharacters.ps1；它会核对同名 Content，避免覆盖项目资产。'
Write-Host '使用 UE 5.6 打开工程；如提示重编译，请安装 Visual Studio 2022 的游戏开发 C++ 和 Windows SDK。'
