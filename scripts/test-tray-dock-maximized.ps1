param(
    [string]$TrayAssembly = (Join-Path (Split-Path -Parent $PSScriptRoot) "build-win\Release\ApexSenseBridgeTray.exe"),
    [ValidateSet("dock", "main", "trigger", "controller", "all")]
    [string]$TargetWindow = "dock"
)

$ErrorActionPreference = "Stop"
if ([Threading.Thread]::CurrentThread.ApartmentState -ne "STA") {
    throw "Run this WPF regression test with Windows PowerShell -STA."
}
if ($TargetWindow -eq "all") {
    foreach ($target in @("dock", "main", "trigger", "controller")) {
        & powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File $PSCommandPath -TrayAssembly $TrayAssembly -TargetWindow $target
        if ($LASTEXITCODE -ne 0) { exit 1 }
    }
    exit 0
}
Add-Type -AssemblyName PresentationFramework, PresentationCore, WindowsBase, System.Windows.Forms
$assembly = [Reflection.Assembly]::LoadFrom((Resolve-Path -LiteralPath $TrayAssembly).Path)
[Windows.Application]::ResourceAssembly = $assembly
# Use a plain WPF application so displaying the test window does not start the tray.
$app = [Windows.Application]::new()
$app.ShutdownMode = [Windows.ShutdownMode]::OnExplicitShutdown
[ApexSenseBridgeTray.Common.LocalizationManager]::Initialize("ru")
[ApexSenseBridgeTray.Common.ThemeManager]::Initialize()
$flags = [Reflection.BindingFlags]"Instance,NonPublic"
$window = $null
$manager = $null
try {
    $settings = New-Object ApexSenseBridgeTray.Models.TraySettings
    $settings.SupportHintShown = $true
    switch ($TargetWindow) {
        "dock" {
            $window = New-Object ApexSenseBridgeTray.DockPresetWindow
            $controls = @("BtnPreview", "BtnSave", "BtnMaximize", "BtnClose")
        }
        "main" {
            $manager = New-Object ApexSenseBridgeTray.Services.EngineSessionManager
            $service = New-Object ApexSenseBridgeTray.Services.CloudGameListService
            $window = New-Object ApexSenseBridgeTray.GameListWindow -ArgumentList @($service, $settings, $null, $manager, $null, $null, "dashboard")
            $window.GetType().GetField("controllerDetection", $flags).GetValue($window).Dispose()
            $controls = @("NavTabDashboard", "NavTabCertified", "NavTabLearned", "NavTabSettings", "PnlGamepadHud", "BtnMaximize")
        }
        "trigger" {
            $window = New-Object ApexSenseBridgeTray.TriggerEffectStudioWindow -ArgumentList @($settings, $null, $null)
            $controls = @("BtnGuide", "BtnMaximize", "BtnClose")
        }
        "controller" {
            $window = New-Object ApexSenseBridgeTray.ControllerTestWindow -ArgumentList @($settings)
            $visible = [Delegate]::CreateDelegate([Windows.DependencyPropertyChangedEventHandler], $window,
                        $window.GetType().GetMethod("OnWindowVisibleChanged", $flags))
            $window.Remove_IsVisibleChanged($visible)
            $controls = @("TabTriggers", "TabAudio", "PnlTestHud", "BtnMaximize", "BtnClose")
        }
    }
    $type = $window.GetType()
    if ($TargetWindow -ne "main") {
        # Do not start hardware polling or pause the live dock helper.
        $loaded = [Delegate]::CreateDelegate([Windows.RoutedEventHandler], $window, $type.GetMethod("OnWindowLoaded", $flags))
        $window.Remove_Loaded($loaded)
    }
    $window.ShowActivated = $false
    $window.ShowInTaskbar = $false
    $window.Show()
    $app.Dispatcher.Invoke([action]{}, [Windows.Threading.DispatcherPriority]::ApplicationIdle)
    $normalSize = [Windows.Size]::new($window.ActualWidth, $window.ActualHeight)
    foreach ($state in @("Maximized", "Normal", "Maximized", "Normal")) {
        $maximize = $type.GetField("BtnMaximize", $flags).GetValue($window)
        $maximize.RaiseEvent([Windows.RoutedEventArgs]::new([Windows.Controls.Button]::ClickEvent))
        $app.Dispatcher.Invoke([action]{}, [Windows.Threading.DispatcherPriority]::ApplicationIdle)
        $window.UpdateLayout()
        if ($window.WindowState -ne $state) { throw "$TargetWindow maximize button did not switch to $state." }
        if ($state -eq "Normal") {
            if ([Math]::Abs($window.ActualWidth - $normalSize.Width) -gt 1 -or
                [Math]::Abs($window.ActualHeight - $normalSize.Height) -gt 1) {
                throw "Restoring from maximized did not keep the original editor size."
            }
            continue
        }
        $handle = [Windows.Interop.WindowInteropHelper]::new($window).Handle
        $work = [Windows.Forms.Screen]::FromHandle($handle).WorkingArea
        $tabs = if ($TargetWindow -eq "main") { @(0,1,2,3) } else { @(-1) }
        foreach ($tab in $tabs) {
            if ($tab -ge 0) {
                $type.GetMethod("SetCurrentTab", $flags).Invoke($window, @([int]$tab))
                $type.GetField("PnlGamepadHud", $flags).GetValue($window).Visibility = "Visible"
                $window.UpdateLayout()
            }
            foreach ($name in $controls) {
                $control = $type.GetField($name, $flags).GetValue($window)
                $topLeft = $control.PointToScreen([Windows.Point]::new(0, 0))
                $bottomRight = $control.PointToScreen([Windows.Point]::new($control.ActualWidth, $control.ActualHeight))
                if (!$control.IsVisible -or $topLeft.X -lt $work.Left - 1 -or $topLeft.Y -lt $work.Top - 1 -or
                    $bottomRight.X -gt $work.Right + 1 -or $bottomRight.Y -gt $work.Bottom + 1) {
                    throw "$name is outside the visible working area in maximized mode."
                }
            }
        }
    }
    Write-Output "PASS: $TargetWindow controls stay inside the monitor work area through maximize/restore."
}
finally {
    if ($window) { $window.Close() }
    if ($manager) {
        ([Threading.Timer]$manager.GetType().GetField("healthTimer", $flags).GetValue($manager)).Dispose()
    }
}
