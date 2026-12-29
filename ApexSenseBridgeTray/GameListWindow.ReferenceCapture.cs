using ApexSenseBridgeTray.Common;
using ApexSenseBridgeTray.Services;
using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Web.Script.Serialization;
using System.Windows;
using System.Windows.Threading;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Runtime.InteropServices;

namespace ApexSenseBridgeTray
{
    public partial class GameListWindow
    {
        private ReferenceCaptureClient referenceClient;
        private DispatcherTimer referenceTimer;
        private uint referenceStartId, referenceRequestId, referenceSeconds;
        private bool referenceStopPending;
        private DateTime referenceAckDeadline;
        private string referenceOutput;

        private const int ReferenceKeyId = 0x5312;
        private IntPtr referenceKeyHandle;
        private HwndSource referenceKeySource;
        private DispatcherTimer referenceArmTimer;
        private string referenceArmedToken, referenceArmedName, referenceArmedKey;
        private uint referenceArmedPid, referenceArmedSeconds;
        private ulong referenceArmedCreated;
        private DateTime referenceArmExpires;
        private bool referencePaired;
        private readonly Queue<Action> referenceAnnotations = new Queue<Action>();
        private Window referenceAnnotationWindow;
        private bool referenceDisarmPending;

        [DllImport("user32.dll")]
        private static extern IntPtr GetForegroundWindow();
        [DllImport("user32.dll")]
        private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);

        private bool ResolveReferenceTarget(out string token, out uint pid, out ulong created, out string name, out uint seconds)
        {
            token = null; pid = 0; created = 0; name = null;
            if (!uint.TryParse(ReferenceDuration.Text, NumberStyles.None, CultureInfo.InvariantCulture, out seconds) ||
                seconds < 1 || seconds > 60)
                throw new InvalidOperationException(LocalizationManager.Get("Loc_ReferenceDurationError"));
            token = sessionManager == null ? null : sessionManager.GetReferenceSessionToken();
            using (var client = ReferenceCaptureClient.Open(token))
                if (client == null) throw new InvalidOperationException(LocalizationManager.Get("Loc_ReferenceNeedBridge"));
            pid = sessionManager.ResolveAudioGameProcess(settings);
            if (pid == 0) pid = CurrentAudioProcess();
            if (pid == 0) throw new InvalidOperationException(LocalizationManager.Get("Loc_ReferenceNeedGame"));
            using (var game = Process.GetProcessById((int)pid))
            {
                if (game.HasExited) throw new InvalidOperationException(LocalizationManager.Get("Loc_ReferenceNeedGame"));
                name = game.ProcessName;
                created = (ulong)game.StartTime.ToUniversalTime().ToFileTimeUtc();
            }
            return true;
        }

        private bool ReferenceTargetStillValid(string token, uint pid, ulong created)
        {
            try
            {
                if (sessionManager == null || sessionManager.GetReferenceSessionToken() != token) return false;
                uint current = sessionManager.ResolveAudioGameProcess(settings);
                if (current == 0) current = CurrentAudioProcess();
                if (current != pid) return false;
                using (var game = Process.GetProcessById((int)pid))
                    return !game.HasExited && (ulong)game.StartTime.ToUniversalTime().ToFileTimeUtc() == created;
            }
            catch { return false; }
        }

        private void ReferenceArmClick(object sender, RoutedEventArgs e)
        {
            if (referenceKeySource != null)
            {
                DisarmReference(true);
                return;
            }
            if (settings?.DeveloperModeEnabled != true || referenceClient != null || !TrainingControls.IsEnabled) return;
            try
            {
                string token, name; uint pid, seconds; ulong created;
                ResolveReferenceTarget(out token, out pid, out created, out name, out seconds);
                string key = ((ComboBoxItem)ReferenceKeys.SelectedItem).Content.ToString();
                if (MessageBox.Show(this, LocalizationManager.Format("Loc_ReferenceArmConfirm", name, pid, seconds, key),
                    LocalizationManager.Get("Loc_ReferenceArm"), MessageBoxButton.YesNo,
                    MessageBoxImage.Question, MessageBoxResult.No) != MessageBoxResult.Yes) return;
                if (!ReferenceTargetStillValid(token, pid, created))
                    throw new InvalidOperationException(LocalizationManager.Get("Loc_ReferenceNeedGame"));

                referenceKeyHandle = new WindowInteropHelper(this).Handle;
                var source = HwndSource.FromHwnd(referenceKeyHandle);
                // Ctrl+Alt+F9/F10/F11; distinct from existing sound +/- binds.
                if (source == null || !RegisterHotKey(referenceKeyHandle, ReferenceKeyId, 0x4003u,
                    (uint)(0x78 + ReferenceKeys.SelectedIndex)))
                    throw new InvalidOperationException(LocalizationManager.Get("Loc_MixKeysBusy"));
                referenceKeySource = source;
                source.AddHook(ReferenceKeyMessage);
                referenceArmedToken = token; referenceArmedPid = pid; referenceArmedCreated = created;
                referenceArmedName = name; referenceArmedSeconds = seconds; referenceArmedKey = key;
                referenceArmExpires = DateTime.UtcNow.AddMinutes(10);
                ReferenceArm.Content = LocalizationManager.Get("Loc_ReferenceDisarm");
                ReferenceKeys.IsEnabled = ReferenceDuration.IsEnabled = ReferenceStart.IsEnabled = false;
                referenceArmTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
                referenceArmTimer.Tick += ReferenceArmPoll;
                referenceArmTimer.Start();
                ReferenceStatus.Text = LocalizationManager.Format("Loc_ReferenceArmed", name, pid, key);
            }
            catch (Exception ex) { DisarmReference(false); ReferenceStatus.Text = ex.Message; }
        }

        private void ReferenceArmPoll(object sender, EventArgs e)
        {
            if (settings?.DeveloperModeEnabled != true || !IsVisible || DateTime.UtcNow >= referenceArmExpires ||
                !ReferenceTargetStillValid(referenceArmedToken, referenceArmedPid, referenceArmedCreated))
                DisarmReference(true);
        }

        private void DisarmReference(bool stop)
        {
            if (referenceArmTimer != null)
            {
                referenceArmTimer.Stop(); referenceArmTimer.Tick -= ReferenceArmPoll; referenceArmTimer = null;
            }
            if (referenceKeySource != null)
            {
                UnregisterHotKey(referenceKeyHandle, ReferenceKeyId);
                if (!referenceKeySource.IsDisposed) referenceKeySource.RemoveHook(ReferenceKeyMessage);
                referenceKeySource = null;
            }
            if (ReferenceArm != null) ReferenceArm.Content = LocalizationManager.Get("Loc_ReferenceArm");
            if (referenceClient != null)
            {
                if (stop)
                {
                    referenceDisarmPending = true;
                    ReferenceStopClick(null, null);
                }
            }
            else
            {
                ReferenceKeys.IsEnabled = ReferenceDuration.IsEnabled = ReferenceStart.IsEnabled = true;
                if (stop) ReferenceStatus.Text = LocalizationManager.Get("Loc_ReferenceDisarmed");
            }
        }

        private IntPtr ReferenceKeyMessage(IntPtr hwnd, int msg, IntPtr wp, IntPtr lp, ref bool handled)
        {
            if (msg != 0x0312 || wp != (IntPtr)ReferenceKeyId) return IntPtr.Zero;
            handled = true;
            if (windowClosed || settings?.DeveloperModeEnabled != true || referenceKeySource == null) return IntPtr.Zero;
            if (referenceClient != null) { ReferenceStopClick(null, null); return IntPtr.Zero; }
            uint foreground;
            GetWindowThreadProcessId(GetForegroundWindow(), out foreground);
            if (!ReferenceHotkeyPolicy.MayStart(referenceArmedPid, foreground, DateTime.UtcNow, referenceArmExpires,
                ReferenceTargetStillValid(referenceArmedToken, referenceArmedPid, referenceArmedCreated), TrainingControls.IsEnabled))
                return IntPtr.Zero;
            try
            {
                BeginReference(referenceArmedToken, referenceArmedPid, referenceArmedCreated, referenceArmedSeconds, true);
            }
            catch (Exception ex)
            {
                ReferenceStatus.Text = ex.Message;
                ShowRecordingBadge(ex.Message, false, true);
            }
            return IntPtr.Zero;
        }

        private void ReferenceStartClick(object sender, RoutedEventArgs e)
        {
            if (settings?.DeveloperModeEnabled != true || referenceClient != null || referenceKeySource != null) return;
            try
            {
                string token, name; uint pid, seconds; ulong created;
                ResolveReferenceTarget(out token, out pid, out created, out name, out seconds);
                if (MessageBox.Show(this, LocalizationManager.Format("Loc_ReferenceConfirm", name, pid, seconds),
                    LocalizationManager.Get("Loc_ReferenceStart"), MessageBoxButton.YesNo,
                    MessageBoxImage.Question, MessageBoxResult.No) != MessageBoxResult.Yes) return;
                BeginReference(token, pid, created, seconds, false);
            }
            catch (Exception ex) { ReferenceStatus.Text = ex.Message; }
        }

        private void BeginReference(string token, uint pid, ulong created, uint seconds, bool shortcut)
        {
            if (!ReferenceTargetStillValid(token, pid, created))
                throw new InvalidOperationException(LocalizationManager.Get("Loc_ReferenceNeedGame"));
            ReferenceCaptureClient client = ReferenceCaptureClient.Open(token);
            try
            {
                uint id;
                if (client == null || !client.Start(pid, seconds, created, out id))
                    throw new InvalidOperationException(LocalizationManager.Get("Loc_ReferenceBusy"));
                referenceClient = client; client = null;
                referenceStartId = referenceRequestId = id;
                referenceSeconds = seconds;
                referenceStopPending = referenceDisarmPending = false;
                referencePaired = false;
                referenceAckDeadline = DateTime.UtcNow.AddSeconds(5);
                referenceOutput = referenceClient.DirectoryFor(id);
                ReferenceFolder.IsEnabled = false;
                ReferenceStart.IsEnabled = false;
                ReferenceStop.IsEnabled = true;
                ReferenceDuration.IsEnabled = ReferenceKeys.IsEnabled = false;
                ReferenceArm.IsEnabled = shortcut;
                RecordPositive.IsEnabled = RecordNegative.IsEnabled = false;
                ReferenceStatus.Text = LocalizationManager.Get("Loc_ReferenceStarting");
                ShowRecordingBadge(ReferenceStatus.Text, true, false, true);
                referenceTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(200) };
                referenceTimer.Tick += ReferencePoll;
                referenceTimer.Start();
            }
            finally { if (client != null) client.Dispose(); }
        }

        private void ReferenceStopClick(object sender, RoutedEventArgs e)
        {
            if (referenceClient == null || referenceStopPending) return;
            try
            {
                uint id;
                if (!referenceClient.Stop(out id))
                {
                    ReferenceStatus.Text = LocalizationManager.Get("Loc_ReferenceBusy");
                    return;
                }
                referenceRequestId = id;
                referenceStopPending = true;
                referenceAckDeadline = DateTime.UtcNow.AddSeconds(5);
                ReferenceStop.IsEnabled = false;
                ReferenceStatus.Text = LocalizationManager.Get("Loc_ReferenceSaving");
                UpdateRecordingBadge(ReferenceStatus.Text);
            }
            catch (Exception ex) { ReferenceStatus.Text = ex.Message; }
        }

        private void ReferencePoll(object sender, EventArgs e)
        {
            try
            {
                if (referenceClient == null) return;
                var status = referenceClient.Read();
                if (status != null && status.Ack == referenceRequestId)
                {
                    if (status.Result != 0)
                    {
                        FinishReference(LocalizationManager.Get("Loc_ReferenceBusy"), false);
                        return;
                    }
                    if (status.Phase == ReferencePhase.Complete && status.CaptureId == referenceStartId)
                    {
                        string report = ReferenceReport();
                        FinishReference(report, true, !referencePaired);
                        return;
                    }
                    if (status.Phase == ReferencePhase.Failed || status.Phase == ReferencePhase.Cancelled ||
                        (referenceStopPending && (status.Phase == ReferencePhase.Idle ||
                         status.CaptureId != referenceStartId)))
                    {
                        FinishReference(LocalizationManager.Get(status.Phase == ReferencePhase.Failed
                            ? "Loc_ReferenceFailed" : "Loc_ReferenceCancelled"), true);
                        return;
                    }
                    if (status.Phase == ReferencePhase.Recording && !referenceStopPending)
                        ReferenceStatus.Text = LocalizationManager.Format("Loc_ReferenceCountdown",
                            referenceSeconds - Math.Min(referenceSeconds, status.ElapsedMs / 1000), referenceSeconds);
                    else if (status.Phase == ReferencePhase.Saving || referenceStopPending)
                        ReferenceStatus.Text = LocalizationManager.Get("Loc_ReferenceSaving");
                }
                else if (DateTime.UtcNow > referenceAckDeadline)
                {
                    // The owner process may still be alive while the engine is
                    // busy. Keep the explicit Stop available and keep polling.
                    ReferenceStatus.Text = LocalizationManager.Get("Loc_ReferenceWaiting");
                    ReferenceStop.IsEnabled = true;
                    referenceStopPending = false;
                }

                UpdateRecordingBadge(ReferenceStatus.Text);
                if (referenceDisarmPending && !referenceStopPending) ReferenceStopClick(null, null);
                if (sessionManager == null || sessionManager.GetReferenceSessionToken() != referenceClient.Token)
                    FinishReference(File.Exists(Path.Combine(referenceOutput, "manifest.json"))
                        ? ReferenceReport() : LocalizationManager.Get("Loc_ReferenceEnded"), true);
            }
            catch (Exception ex) { FinishReference(ex.Message, true); }
        }

        private string ReferenceReport()
        {
            try
            {
                var json = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(
                    File.ReadAllText(Path.Combine(referenceOutput, "manifest.json")));
                long gameValid=0, gameTotal=0, nativeValid=0, nativeTotal=0;
                foreach (var item in (IEnumerable)json["tracks"])
                {
                    var track = (Dictionary<string, object>)item;
                    if ((string)track["name"] == "game")
                    {
                        gameValid = Convert.ToInt64(track["valid_frames"]); gameTotal = Convert.ToInt64(track["frames"]);
                    }
                    else
                    {
                        nativeValid += Convert.ToInt64(track["valid_frames"]); nativeTotal += Convert.ToInt64(track["frames"]);
                    }
                }
                referencePaired = Convert.ToBoolean(json["has_paired_coverage"]);
                return LocalizationManager.Format(referencePaired
                    ? "Loc_ReferenceComplete" : "Loc_ReferenceNoPairs", gameValid, gameTotal, nativeValid, nativeTotal) +
                    "\n" + referenceOutput;
            }
            catch { return LocalizationManager.Get("Loc_ReferenceFailed") + "\n" + referenceOutput; }
        }

        private void FinishReference(string message, bool allowFolder, bool error = true)
        {
            if (referenceTimer != null)
            {
                referenceTimer.Stop(); referenceTimer.Tick -= ReferencePoll; referenceTimer = null;
            }
            string token = referenceClient == null ? null : referenceClient.Token;
            uint captureId = referenceStartId;
            string directory = referenceOutput;
            if (referenceClient != null) { referenceClient.Dispose(); referenceClient = null; }
            bool armed = referenceKeySource != null;
            ReferenceStart.IsEnabled = !armed;
            ReferenceStop.IsEnabled = false;
            ReferenceDuration.IsEnabled = ReferenceKeys.IsEnabled = !armed;
            ReferenceArm.IsEnabled = true;
            RecordPositive.IsEnabled = RecordNegative.IsEnabled = true;
            ReferenceFolder.IsEnabled = allowFolder && referenceOutput != null && Directory.Exists(referenceOutput);
            ReferenceStatus.Text = message + (armed ? "\n" + LocalizationManager.Format("Loc_ReferenceArmed", referenceArmedName, referenceArmedPid, referenceArmedKey) : "");
            ShowRecordingBadge(message.Split('\n')[0], false, error);
            if (settings?.DeveloperModeEnabled == true && referencePaired && token != null && directory != null)
            {
                referenceAnnotations.Enqueue(() => ShowReferenceAnnotation(directory, token, captureId));
                ShowNextReferenceAnnotation();
            }
            referencePaired = false;
        }

        private void ShowNextReferenceAnnotation()
        {
            if (windowClosed || settings?.DeveloperModeEnabled != true || referenceAnnotationWindow != null || referenceAnnotations.Count == 0) return;
            referenceAnnotations.Dequeue()();
        }

        private void ShowReferenceAnnotation(string directory, string token, uint captureId)
        {
            // Nonmodal and initially non-activated. Clicking allows normal
            // keyboard entry; no injected game hooks or focus changes.
            var panel = new StackPanel { Margin = new Thickness(14) };
            panel.Children.Add(new TextBlock { Text = LocalizationManager.Get("Loc_ReferenceAnnotationHint"),
                TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0,0,0,8) });
            var input = new TextBox { MaxLength = 500, AcceptsReturn = true, TextWrapping = TextWrapping.Wrap,
                MinHeight = 55, Margin = new Thickness(0,0,0,8) };
            panel.Children.Add(input);
            var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right };
            var save = new Button { Content = LocalizationManager.Get("Loc_ReferenceAnnotationSave"), MinWidth = 75,
                IsEnabled = false, Margin = new Thickness(0,0,8,0) };
            var skip = new Button { Content = LocalizationManager.Get("Loc_ReferenceAnnotationSkip"), MinWidth = 75 };
            actions.Children.Add(save); actions.Children.Add(skip); panel.Children.Add(actions);
            var status = new TextBlock { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0,6,0,0) };
            panel.Children.Add(status);
            var dialog = new Window {
                Title = LocalizationManager.Get("Loc_ReferenceAnnotationTitle"), ShowActivated = false,
                Topmost = true, ShowInTaskbar = false, Width = 350, SizeToContent = SizeToContent.Height,
                ResizeMode = ResizeMode.NoResize, WindowStyle = WindowStyle.ToolWindow,
                Left = Math.Max(SystemParameters.WorkArea.Left, SystemParameters.WorkArea.Right - 372),
                Top = SystemParameters.WorkArea.Top + 22, Content = panel
            };
            referenceAnnotationWindow = dialog;
            input.TextChanged += delegate { save.IsEnabled = !string.IsNullOrWhiteSpace(input.Text); };
            save.Click += delegate {
                try { ReferenceHotkeyPolicy.SaveAnnotation(directory, token, captureId, input.Text); dialog.Close(); }
                catch (Exception ex) { status.Text = ex.Message; }
            };
            skip.Click += delegate { dialog.Close(); };
            dialog.Closed += delegate {
                referenceAnnotationWindow = null;
                if (!windowClosed) Dispatcher.BeginInvoke(new Action(ShowNextReferenceAnnotation));
            };
            dialog.Show();
        }

        private void ReferenceFolderClick(object sender, RoutedEventArgs e)
        {
            try
            {
                if (referenceOutput != null && Directory.Exists(referenceOutput))
                    Process.Start(new ProcessStartInfo { FileName = referenceOutput, UseShellExecute = true });
            }
            catch (Exception ex) { ReferenceStatus.Text = ex.Message; }
        }

        private void StopReferenceCaptureOnClose()
        {
            DisarmReference(false);
            referenceAnnotations.Clear();
            if (referenceAnnotationWindow != null) referenceAnnotationWindow.Close();
            if (referenceTimer != null)
            {
                referenceTimer.Stop(); referenceTimer.Tick -= ReferencePoll; referenceTimer = null;
            }
            if (referenceClient != null)
            {
                try { uint ignored; referenceClient.Stop(out ignored); }
                catch { }
                referenceClient.Dispose(); referenceClient = null;
            }
        }
    }
}
