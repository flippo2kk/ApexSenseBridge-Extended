using ApexSenseBridgeTray.Common;
using System;
using System.Diagnostics;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;

namespace ApexSenseBridgeTray.Services
{
    /// <summary>
    /// Keeps the controller free while a gamepad firmware updater runs, so the
    /// user does not have to fully exit the Tray. Flydigi's desktop Space Station
    /// spawns FirmwareConsole.exe for the actual flash; BurnTool and
    /// hid_boot_command are covered as well. Merely having the Space Station
    /// window open is deliberately NOT treated as firmware activity: the web
    /// app is allowed to run alongside a bridge and is often kept open in the
    /// background.
    ///
    /// A firmware update is multi-stage: FirmwareConsole is launched once per
    /// chip and may exit and be relaunched after several seconds or even after
    /// a longer pause between stages. The guard therefore does not resume as
    /// soon as the first FirmwareConsole exits:
    ///   * once a flasher has been seen while the desktop Space Station app is
    ///     open, the hold lasts while that app remains open (covers arbitrary
    ///     gaps, prompts and relaunches between stages);
    ///   * after the Space Station app closes, the hold is kept for a short
    ///     settle period (10 s) so a quick relaunch does not race the helpers;
    ///   * if a flasher runs without the Space Station app, the hold is kept
    ///     for a 60 s quiet period after its last exit to cover restarts;
    ///   * a manual "Pause for gamepad firmware update" tray toggle covers the
    ///     web/PWA Space Station (WebHID flashing inside the browser, no process
    ///     to watch) and any other updater.
    ///
    /// Newly started firmware utilities and the APEX 6 bootloader request a
    /// full application exit. A pre-existing utility or manual hold pauses the
    /// bridge and HID helpers while keeping the Tray available.
    /// </summary>
    internal static class FirmwareUpdateGuard
    {
        private const int PollMilliseconds = 350;
        /// <summary>After a headless flasher exits, wait this long for a relaunch.</summary>
        internal const int FlasherRestartGraceMilliseconds = 60000;
        /// <summary>After the Space Station app closes, wait this long for controller re-enumeration / a quick relaunch.</summary>
        internal const int SpaceStationCloseSettleMilliseconds = 10000;

        private static readonly object sync = new object();
        private static Timer monitorTimer;
        private static int started;
        private static volatile bool autoDetected;
        private static volatile bool manualHold;
        private static int lastActive;
        private static string detectedSource = string.Empty;
        private static DateTime lastFlasherSeenUtc;
        private static DateTime lastSpaceStationShellSeenUtc;
        private static bool shellSeenWithFlasher;
        private static readonly HashSet<int> observedFlashers = new HashSet<int>();
        private static bool initialScanComplete;
        private static int scanInProgress;
        private static int automaticExitSignaled;
        private static bool confirmedConsoleClosed;
        private const string Apex6BootloaderPrefix = @"USB\VID_37D7&PID_2F05";

        // Enumerate present USB devnodes without opening any HID handle.
        private const uint PresentUsbEnumerator = 0x101;
        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)]
        private static extern int CM_Get_Device_ID_List_Size(out uint size, string filter, uint flags);
        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)]
        private static extern int CM_Get_Device_ID_List(string filter, [Out] char[] buffer, uint size, uint flags);

        internal static bool IsApex6BootloaderId(string instanceId)
        {
            return !string.IsNullOrEmpty(instanceId) &&
                (instanceId.StartsWith(Apex6BootloaderPrefix + "\\", StringComparison.OrdinalIgnoreCase) ||
                 instanceId.StartsWith(Apex6BootloaderPrefix + "&", StringComparison.OrdinalIgnoreCase));
        }

        internal static bool IsApex6BootloaderPresent()
        {
            try
            {
                uint size;
                if (CM_Get_Device_ID_List_Size(out size, "USB", PresentUsbEnumerator) != 0 || size == 0)
                    return false;
                var buffer = new char[size];
                if (CM_Get_Device_ID_List("USB", buffer, size, PresentUsbEnumerator) != 0)
                    return false;
                foreach (string instanceId in new string(buffer).Split('\0'))
                    if (IsApex6BootloaderId(instanceId)) return true;
            }
            catch { }
            return false;
        }

        public static bool IsActive { get { return autoDetected || manualHold; } }
        public static bool AutoDetected { get { return autoDetected; } }
        public static bool ManualHold { get { return manualHold; } }
        public static string DetectedSource { get { return detectedSource ?? string.Empty; } }

        /// <summary>Raised when the combined active state changes (not for every poll).</summary>
        public static event Action<bool> StateChanged;
        public static event Action<string> FlashStarted;

        public static void Start()
        {
            if (Interlocked.Exchange(ref started, 1) != 0) return;
            try
            {
                monitorTimer = new Timer(Scan, null, 0, PollMilliseconds);
            }
            catch (Exception ex)
            {
                Interlocked.Exchange(ref started, 0);
                try { AppLog.WriteLine("tray_crash.log", "[FirmwareMode] Guard timer start failed: " + ex.Message); } catch { }
            }
        }

        public static void Stop()
        {
            if (Interlocked.Exchange(ref started, 0) == 0) return;
            Timer timer = monitorTimer;
            monitorTimer = null;
            try { if (timer != null) timer.Dispose(); } catch { }
        }

        /// <summary>Fallback pause toggle from the tray menu.</summary>
        public static void SetManualPause(bool value)
        {
            bool changed;
            lock (sync)
            {
                changed = manualHold != value;
                manualHold = value;
            }
            if (changed) Evaluate("manual");
        }

        internal static void ResumeAfterConfirmedConsoleClose()
        {
            lock (sync) confirmedConsoleClosed = true;
        }

        private static void Scan(object state)
        {
            if (Interlocked.Exchange(ref scanInProgress, 1) != 0) return;
            try
            {
                DateTime now = DateTime.UtcNow;
                string flasherName;
                bool shellRunning;
                bool freshFlasher;
                bool flasherRunning = DetectFirmwareActivity(out flasherName, out shellRunning, out freshFlasher);
                bool bootloaderPresent = IsApex6BootloaderPresent();
                string flashSource = bootloaderPresent ? "usb:37D7:2F05" : "process:" + flasherName;
                if (bootloaderPresent) flasherRunning = true;

                bool sourceChangedWhileActive = false;
                lock (sync)
                {
                    if (confirmedConsoleClosed && !flasherRunning)
                    {
                        confirmedConsoleClosed = false;
                        autoDetected = false;
                        shellSeenWithFlasher = false;
                        detectedSource = string.Empty;
                    }
                    else if (flasherRunning)
                    {
                        if (freshFlasher || bootloaderPresent) confirmedConsoleClosed = false;
                        autoDetected = true;
                        lastFlasherSeenUtc = now;
                        if (shellRunning)
                        {
                            shellSeenWithFlasher = true;
                            lastSpaceStationShellSeenUtc = now;
                        }
                        sourceChangedWhileActive = !string.Equals(
                            detectedSource, flashSource, StringComparison.Ordinal);
                        detectedSource = flashSource;
                    }
                    else if (autoDetected)
                    {
                        if (shellRunning && !shellSeenWithFlasher)
                        {
                            shellSeenWithFlasher = true;
                            lastSpaceStationShellSeenUtc = now;
                        }
                        if (shellSeenWithFlasher)
                        {
                            bool shellStillThere = shellRunning;
                            if (shellStillThere)
                                lastSpaceStationShellSeenUtc = now;
                            double sinceShell = (now - lastSpaceStationShellSeenUtc).TotalMilliseconds;
                            double sinceFlasher = (now - lastFlasherSeenUtc).TotalMilliseconds;
                            if (shellStillThere)
                            {
                                string hold = "hold:Flydigi Space Station app open after flasher";
                                sourceChangedWhileActive = detectedSource != hold;
                                detectedSource = hold;
                            }
                            else if (sinceShell < SpaceStationCloseSettleMilliseconds ||
                                     sinceFlasher < SpaceStationCloseSettleMilliseconds)
                            {
                                string hold = "hold:Space Station closing settle";
                                sourceChangedWhileActive = detectedSource != hold;
                                detectedSource = hold;
                            }
                            else
                            {
                                autoDetected = false;
                                shellSeenWithFlasher = false;
                                detectedSource = string.Empty;
                            }
                        }
                        else if ((now - lastFlasherSeenUtc).TotalMilliseconds < FlasherRestartGraceMilliseconds)
                        {
                            string hold = "hold:flasher restart grace";
                            sourceChangedWhileActive = detectedSource != hold;
                            detectedSource = hold;
                        }
                        else
                        {
                            autoDetected = false;
                            detectedSource = string.Empty;
                        }
                    }
                    else if (!string.IsNullOrEmpty(detectedSource))
                    {
                        detectedSource = string.Empty;
                    }
                }

                if (sourceChangedWhileActive && autoDetected)
                {
                    try
                    {
                        AppLog.WriteLine("tray_detection.log",
                            "[FirmwareMode] Guard hold active: auto=True manual=" + manualHold +
                            " source='" + detectedSource + "'.");
                    }
                    catch { }
                }
                // A stale FirmwareConsole may remain after a failed flash. Keep
                // the controller paused on startup, but only auto-exit for a new
                // process or a controller actively in its firmware bootloader.
                if ((freshFlasher || bootloaderPresent) &&
                    Interlocked.Exchange(ref automaticExitSignaled, 1) == 0)
                {
                    Action<string> handler = FlashStarted;
                    if (handler != null) handler(flashSource);
                }
                Evaluate("auto");
            }
            catch
            {
                // A process can exit between enumeration and reading its name;
                // the next poll retries. Never let the guard crash the Tray.
            }
            finally { Interlocked.Exchange(ref scanInProgress, 0); }
        }

        private static void Evaluate(string reason)
        {
            bool notify;
            bool now;
            lock (sync)
            {
                now = autoDetected || manualHold;
                int nowInt = now ? 1 : 0;
                notify = lastActive != nowInt;
                lastActive = nowInt;
            }
            if (!notify) return;

            try
            {
                AppLog.WriteLine("tray_detection.log",
                    "[FirmwareMode] Guard active=" + (now ? "true" : "false") +
                    " reason=" + reason +
                    " auto=" + autoDetected +
                    " manual=" + manualHold +
                    " source='" + detectedSource + "'.");
            }
            catch { }

            try
            {
                Action<bool> handler = StateChanged;
                if (handler != null) handler(now);
            }
            catch (Exception ex)
            {
                try { AppLog.WriteLine("tray_crash.log", "[FirmwareMode] StateChanged handler failed: " + ex); } catch { }
            }
        }

        private static bool DetectFirmwareActivity(out string flasherName, out bool spaceStationShellRunning, out bool freshFlasher)
        {
            flasherName = string.Empty;
            spaceStationShellRunning = false;
            freshFlasher = false;
            try
            {
                Process[] processes = Process.GetProcesses();
                try
                {
                    bool found = false;
                    var currentFlashers = new HashSet<int>();
                    for (int i = 0; i < processes.Length; i++)
                    {
                        string name = null;
                        try { name = processes[i].ProcessName; } catch { }
                        if (IsSpaceStationShellName(name))
                        {
                            spaceStationShellRunning = true;
                            continue;
                        }
                        if (IsFirmwareUtilityName(name))
                        {
                            int pid = processes[i].Id;
                            currentFlashers.Add(pid);
                            bool newlyStarted = false;
                            if (!observedFlashers.Contains(pid) && IsKnownFlasherName(name))
                            {
                                if (initialScanComplete) newlyStarted = true;
                                else
                                {
                                    try { newlyStarted = (DateTime.UtcNow - processes[i].StartTime.ToUniversalTime()).TotalSeconds < 30; }
                                    catch { }
                                }
                            }
                            if (!found || newlyStarted) flasherName = name;
                            freshFlasher |= newlyStarted;
                            found = true;
                        }
                    }
                    observedFlashers.Clear();
                    observedFlashers.UnionWith(currentFlashers);
                    initialScanComplete = true;
                    return found;
                }
                finally
                {
                    for (int i = 0; i < processes.Length; i++)
                    {
                        try { processes[i].Dispose(); } catch { }
                    }
                }
            }
            catch { }
            return false;
        }

        /// <summary>
        /// The desktop Flydigi Space Station shell (not SpaceStationService,
        /// xHaptics Engine or HidHideWatchdog, which always run in background).
        /// Used only to extend a firmware hold that already started: opening the
        /// shell alone never pauses the Tray.
        /// </summary>
        internal static bool IsSpaceStationShellName(string processName)
        {
            if (string.IsNullOrWhiteSpace(processName)) return false;
            string name = processName.Trim();
            return name.Equals("Flydigi Space Station", StringComparison.OrdinalIgnoreCase) ||
                   name.StartsWith("Flydigi Space Station ", StringComparison.OrdinalIgnoreCase);
        }

        /// <summary>
        /// Names of Flydigi's firmware flash tools. The always-on
        /// SpaceStationService, xHaptics Engine, HidHideWatchdog and the Space
        /// Station shell are deliberately not matched here.
        /// </summary>
        private static bool IsKnownFlasherName(string name)
        {
            return name.IndexOf("FirmwareConsole", StringComparison.OrdinalIgnoreCase) >= 0 ||
                name.IndexOf("BurnTool", StringComparison.OrdinalIgnoreCase) >= 0 ||
                name.IndexOf("hid_boot_command", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        internal static bool IsFirmwareUtilityName(string processName)
        {
            if (string.IsNullOrWhiteSpace(processName)) return false;
            string name = processName.Trim();
            if (IsKnownFlasherName(name)) return true;
            if (name.StartsWith("Flydigi", StringComparison.OrdinalIgnoreCase) &&
                name.IndexOf("Space Station", StringComparison.OrdinalIgnoreCase) < 0 &&
                name.IndexOf("Service", StringComparison.OrdinalIgnoreCase) < 0 &&
                name.IndexOf("xHaptics", StringComparison.OrdinalIgnoreCase) < 0 &&
                name.IndexOf("HidHide", StringComparison.OrdinalIgnoreCase) < 0)
            {
                // Future Flydigi flasher/updater with a different executable name.
                return true;
            }
            return false;
        }
    }
}
