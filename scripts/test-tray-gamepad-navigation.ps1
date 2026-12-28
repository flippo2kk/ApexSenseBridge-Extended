param(
    [string]$TrayAssembly = (Join-Path (Split-Path -Parent $PSScriptRoot) "build-win\Release\ApexSenseBridgeTray.exe")
)

$ErrorActionPreference = "Stop"
if ([Threading.Thread]::CurrentThread.ApartmentState -ne "STA") {
    throw "Run this WPF regression test with Windows PowerShell -STA."
}
$TrayAssembly = (Resolve-Path -LiteralPath $TrayAssembly).Path
Add-Type -AssemblyName PresentationFramework, PresentationCore, WindowsBase
$trayResourceAssembly = [Reflection.Assembly]::LoadFrom($TrayAssembly)
[System.Windows.Application]::ResourceAssembly = $trayResourceAssembly
$app = New-Object ApexSenseBridgeTray.App
$app.InitializeComponent()
[ApexSenseBridgeTray.Common.LocalizationManager]::Initialize("en")
[ApexSenseBridgeTray.Common.ThemeManager]::Initialize()
$flags = [Reflection.BindingFlags]"Instance,NonPublic"
$windowType = [ApexSenseBridgeTray.GameListWindow]
$managerType = [ApexSenseBridgeTray.Services.EngineSessionManager]
$manager = New-Object ApexSenseBridgeTray.Services.EngineSessionManager
$settings = New-Object ApexSenseBridgeTray.Models.TraySettings
$window = $null
function Get-Control([string]$name) { $windowType.GetField($name, $flags).GetValue($window) }
function Call([string]$name, [object[]]$arguments = @()) { $windowType.GetMethod($name, $flags).Invoke($window, $arguments) }
function Get-Names($items) { @($items | ForEach-Object { $_.Name }) -join "," }
try {
    # The window is never shown: OnEffectSettingChanged ignores changes until IsLoaded,
    # so slider moves below never write user settings.
    $window = New-Object ApexSenseBridgeTray.GameListWindow -ArgumentList @(
        (New-Object ApexSenseBridgeTray.Services.CloudGameListService), $settings, $null, $manager, $null, $null, "settings")
    $windowType.GetField("controllerDetection", $flags).GetValue($window).Dispose()
    $windowType.GetField("gamepadNav", $flags).GetValue($window).Stop()
    $count = 0

    # The controller page includes only the connected model's controls.
    (Get-Control "SettingsControllerTab").IsChecked = $true
    foreach ($status in @("apex4", "apex5", "apex6", "disconnected")) {
        Call "UpdateControllerStatus" @($status)
        $names = Get-Names (Call "GetSettingsCol1Items" @($true))
        if ($names -match "TileSpeakerAudioRouting|ChkAudioHaptics|TileSettingSeason") { throw "Another settings page is navigable" }
        if (($names -match "RowTriggerStrength") -ne ($status -ne "disconnected")) { throw "Wrong trigger availability for $status" }
        if (($names -match "TileSettingTouchpadStick") -ne ($status -in @("apex5","apex6"))) { throw "Wrong stick availability for $status" }
        $count++
    }

    Call "UpdateControllerStatus" @("apex5")
    $slider = Get-Control "SliderTriggerStrength"
    $row = [array]::IndexOf((Call "GetSettingsCol1Items" @($true)), (Get-Control "RowTriggerStrength"))
    Call "SetSettingsNav" @(1, $row)
    $start = $slider.Value
    Call "OnGamepadLeft"
    if ($slider.Value -ne [Math]::Max(0, $start - 5)) { throw "Left did not lower trigger strength" }
    Call "OnGamepadRight"
    if ($slider.Value -ne $start) { throw "Right did not restore trigger strength" }
    $count++

    (Get-Control "SettingsGeneralTab").IsChecked = $true
    $settings.AutoDetectGames = $false
    Call "UpdateSettingsView"
    $names = Get-Names (Call "GetSettingsCol1Items" @($true))
    if ($names -match "TileSettingAdaptive|TileSettingHaptic|RowTriggerStrength|BtnCheckUpdates") { throw "Unexpected general setting: $names" }
    if ($names -notmatch "ChkWaitController" -or $names -notmatch "TileSettingDualBridge") { throw "General controls missing" }
    $count++

    (Get-Control "SettingsSoundTab").IsChecked = $true
    $names = Get-Names (Call "GetSettingsCol1Items" @($true))
    if ($names -notmatch "ChkAudioHaptics" -or $names -match "TileSpeakerAudioRouting|TileSettingSeason") { throw "Sound haptics not reachable" }
    (Get-Control "SettingsAudioTab").IsChecked = $true
    $names = Get-Names (Call "GetSettingsCol1Items" @($true))
    if ($names -notmatch "TileSpeakerAudioRouting" -or $names -match "ChkAudioHaptics") { throw "Audio routing not reachable" }
    $count++

    (Get-Control "SettingsHelpTab").IsChecked = $true
    $names = Get-Names (Call "GetSettingsCol1Items" @($true))
    if ($names -notmatch "BtnCheckUpdates" -or $names -match "ChkAudioHaptics") { throw "Help page navigation is incorrect" }
    $count++

    # The existing window chrome remains interactive.
    $maximize = Get-Control "BtnMaximize"
    $chrome = [Windows.Shell.WindowChrome]::GetWindowChrome($window)
    if ($chrome.CaptionHeight -le 0 -or -not [Windows.Shell.WindowChrome]::GetIsHitTestVisibleInChrome($maximize)) { throw "Caption not hit-testable" }
    $maximize.RaiseEvent([Windows.RoutedEventArgs]::new([Windows.Controls.Button]::ClickEvent))
    if ($window.WindowState -ne "Maximized") { throw "Maximize failed" }
    $maximize.RaiseEvent([Windows.RoutedEventArgs]::new([Windows.Controls.Button]::ClickEvent))
    if ($window.WindowState -ne "Normal") { throw "Restore failed" }
    $count++

    # Home row 0: action tiles, replaced by recovery buttons when a session awaits a decision.
    if ((Get-Names (Call "GetDashboardActionItems" @($true))) -ne "") { throw "Hidden home tab is navigable" }
    Call "SetCurrentTab" @([int]0)
    $names = Get-Names (Call "GetDashboardActionItems" @($true))
    if ($names -ne "TileManualBridge,TileDualBridge,TileJumpGames,TileJumpLearned") { throw "Home actions: $names" }
    if ((Get-Control "TileDualBridge") -eq $null -or (Get-Control "TileSettingDualBridge") -eq $null) {
        throw "Dual bridge tiles are missing"
    }
    (Get-Control "PnlSessionRecovery").Visibility = "Visible"
    $names = Get-Names (Call "GetDashboardActionItems" @($true))
    if ($names -ne "BtnResumeSession,BtnDismissRecovery") { throw "Recovery actions: $names" }
    (Get-Control "PnlSessionRecovery").Visibility = "Collapsed"
    $count++

    # View cycles the certified-games filter.
    Call "CycleGameFilter"
    if ((Get-Control "RadMyGames").IsChecked -ne $true) { throw "View did not advance the filter to My games" }
    Call "CycleGameFilter"
    if ((Get-Control "RadAdaptive").IsChecked -ne $true) { throw "View did not advance the filter" }
    Call "CycleGameFilter"; Call "CycleGameFilter"
    if ((Get-Control "RadExcluded").IsChecked -ne $true) { throw "View did not reach the Excluded filter" }
    Call "CycleGameFilter"
    if ((Get-Control "RadAll").IsChecked -ne $true) { throw "Filter cycle did not wrap" }
    $count++

    Write-Output "PASS: $count gamepad navigation scenarios; no user settings written."
} finally {
    if ($window) { $window.Close() }
    ([Threading.Timer]$managerType.GetField("healthTimer", $flags).GetValue($manager)).Dispose()
    $app.Shutdown()
}
