using ApexSenseBridge.Common;
using ApexSenseBridgeTray.Common;
using ApexSenseBridgeTray.Models;
using ApexSenseBridgeTray.Services;
using Microsoft.Win32;
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Runtime.InteropServices;
using System.Windows.Media;
using System.Windows.Threading;

namespace ApexSenseBridgeTray
{
    public partial class GameListWindow
    {
        private static readonly string[] SoundClasses = new[] { "Clash", "Strike", "Swing", "Shot", "Step", "Engine", "Rhythm" }
            .Concat(AudioHapticsMix.WaterNames).ToArray();
        private static readonly string SoundDirectory = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "ApexSenseBridge");
        private static readonly string PersonalModel = Path.Combine(SoundDirectory, "haptic-sound-model.asbe");
        private static readonly string PreviousModel = PersonalModel + ".previous";
        private string[] positiveSounds = new string[0], negativeSounds = new string[0];
        private byte[] trainedModel;
        private bool updatingSoundTargets;

        private string draftModelFile = string.Empty;
        private bool updatingReferenceModelSelector;

        private static readonly string[] ModelModes = { "auto", "stock", "personal", "file" };

        private bool soundTrainingInitialized;

        private void UpdateDeveloperAudioTabVisibility()
        {
            if (SettingsSoundTab == null) return;
            bool show = TraySettings.ShowDeveloperAudioHapticsTab(settings?.DeveloperModeEnabled == true,
                lastControllerStatus, SettingsSoundTab.Visibility == Visibility.Visible);
            var visibility = show ? Visibility.Visible : Visibility.Collapsed;
            if (SettingsSoundTab.Visibility == visibility) return;
            if (!show && SettingsSoundTab.IsChecked == true && SettingsGeneralTab != null)
                SettingsGeneralTab.IsChecked = true;
            SettingsSoundTab.Visibility = visibility;
            if (!show && SettingsSound != null) SettingsSound.Visibility = Visibility.Collapsed;
        }

        private void UpdateDeveloperModeView()
        {
            bool enabled = settings?.DeveloperModeEnabled == true;
            bool becomingVisible = enabled && CardSoundTraining.Visibility != Visibility.Visible;
            CardSoundTraining.Visibility = enabled ? Visibility.Visible : Visibility.Collapsed;
            UpdateSettingToggle(BadgeDeveloperMode, DotDeveloperMode, enabled);
            UpdateDeveloperAudioTabVisibility();
            if (!becomingVisible) return;
            InitializeSoundTargets();
            if (!soundTrainingInitialized)
            {
                InitializeSoundModelSelector();
                soundTrainingInitialized = true;
            }
        }

        private void OnDeveloperModeToggled(object sender, System.Windows.Input.MouseButtonEventArgs e)
        {
            if (settings == null) return;
            settings.DeveloperModeEnabled = !settings.DeveloperModeEnabled;
            settings.Save();
            if (!settings.DeveloperModeEnabled)
            {
                ReleaseSoundKeys();
                SoundKeys.SelectedIndex = 0;
                DisarmReference(true);
                referenceAnnotations.Clear();
                if (referenceAnnotationWindow != null) referenceAnnotationWindow.Close();
                StopClip();
                HideRecordingBadge();
            }
            UpdateDeveloperModeView();
            UpdateGameAudioHaptics();
        }

        private void InitializeSoundModelSelector()
        {
            if (settings == null || SoundModelChoice == null) return;
            updatingReferenceModelSelector = true;
            draftModelFile = settings.AudioHapticsModelFile ?? string.Empty;
            SoundModelChoice.SelectedIndex = Array.IndexOf(ModelModes, TraySettings.NormalizeAudioModelMode(settings.AudioHapticsModelMode));
            updatingReferenceModelSelector = false;
            RefreshModelSelectorPath();
            SoundModelSelectionStatus.Text = LocalizationManager.Get("Loc_SoundModelNextSession");
        }

        private string SelectedModelPath(string mode)
        {
            if (mode == "personal") return PersonalModel;
            if (mode == "stock")
            {
                string engine = InstallLocator.ResolveEngine();
                return Path.Combine(Path.GetDirectoryName(engine), "Data", "haptic-sound-model.asbe");
            }
            return mode == "file" ? draftModelFile : string.Empty;
        }

        private string SelectedModelMode()
        {
            int index = SoundModelChoice.SelectedIndex;
            return index >= 0 && index < ModelModes.Length ? ModelModes[index] : "auto";
        }

        private void RefreshModelSelectorPath()
        {
            if (SoundModelPath == null) return;
            string mode = SelectedModelMode();
            try
            {
                SoundModelPath.Text = mode == "auto" ? LocalizationManager.Get("Loc_SoundModelAutoPath") : SelectedModelPath(mode);
                SoundModelPath.ToolTip = SoundModelPath.Text;
                SoundModelApply.IsEnabled = mode != "file" || !string.IsNullOrWhiteSpace(draftModelFile);
            }
            catch (Exception ex) { SoundModelPath.Text = ex.Message; SoundModelApply.IsEnabled = false; }
        }

        private void OnSoundModelChoiceChanged(object sender, SelectionChangedEventArgs e)
        {
            if (updatingReferenceModelSelector || SoundModelSelectionStatus == null) return;
            RefreshModelSelectorPath();
            SoundModelSelectionStatus.Text = LocalizationManager.Get("Loc_SoundModelNotApplied");
        }

        private void ChooseSoundModelFile(object sender, RoutedEventArgs e)
        {
            var dialog = new OpenFileDialog {
                Title = LocalizationManager.Get("Loc_SoundModelBrowse"), Filter = "ASBE (*.asbe)|*.asbe|All files (*.*)|*.*",
                CheckFileExists = true, Multiselect = false
            };
            if (dialog.ShowDialog(this) != true) return;
            draftModelFile = dialog.FileName;
            SoundModelChoice.SelectedIndex = 3;
            RefreshModelSelectorPath();
            SoundModelSelectionStatus.Text = LocalizationManager.Get("Loc_SoundModelNotApplied");
        }

        private async void ApplySoundModelSelection(object sender, RoutedEventArgs e)
        {
            if (settings == null) return;
            string mode = SelectedModelMode();
            string path;
            SoundModelSelector.IsEnabled = false;
            try
            {
                path = SelectedModelPath(mode);
                if (mode != "auto")
                {
                    if (!string.Equals(Path.GetExtension(path), ".asbe", StringComparison.OrdinalIgnoreCase))
                        throw new InvalidDataException(LocalizationManager.Get("Loc_SoundModelUnsupported"));
                    if (!File.Exists(path)) throw new FileNotFoundException(LocalizationManager.Get("Loc_SoundModelMissing"));
                    SoundModelSelectionStatus.Text = LocalizationManager.Get("Loc_SoundModelValidating");
                    await Task.Run(() => ValidateSoundModelFile(path));
                }
                if (windowClosed) return;
                lock (settings)
                {
                    settings.AudioHapticsModelMode = mode;
                    settings.AudioHapticsModelFile = mode == "file" ? path : string.Empty;
                }
                settings.Save();
                if (mode != "file") draftModelFile = string.Empty;
                SoundModelSelectionStatus.Text = LocalizationManager.Get("Loc_SoundModelApplied");
            }
            catch (Exception ex)
            {
                SoundModelSelectionStatus.Text = LocalizationManager.Format("Loc_SoundModelInvalid", ex.Message);
            }
            finally { SoundModelSelector.IsEnabled = true; RefreshModelSelectorPath(); }
        }

        private static void ValidateSoundModelFile(string path)
        {
            // Use the exact native ASBE parser, read-only and no HID/audio.
            string engine = InstallLocator.ResolveEngine();
            if (!File.Exists(engine)) throw new FileNotFoundException(LocalizationManager.Get("Loc_ErrEngineMissing"));
            if (System.Text.Encoding.UTF8.GetByteCount(path) > 4096 || path.Any(c => char.IsControl(c)))
                throw new InvalidDataException(LocalizationManager.Get("Loc_SoundModelUnsupported"));
            var info = new ProcessStartInfo(engine, "validate-sound-model") {
                UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true
            };
            using (var process = Process.Start(info))
            {
                var stdout = process.StandardOutput.ReadToEndAsync();
                var stderr = process.StandardError.ReadToEndAsync();
                using (var input = new StreamWriter(process.StandardInput.BaseStream, new UTF8Encoding(false)))
                    input.WriteLine(path);
                if (!process.WaitForExit(5000))
                {
                    try { process.Kill(); } catch { }
                    throw new IOException(LocalizationManager.Get("Loc_SoundModelValidationTimeout"));
                }
                if (process.ExitCode != 0 || stdout.Result.Trim() != "valid")
                    throw new InvalidDataException(stderr.Result.Trim());
            }
        }

        private static uint TrainedWaterMask()
        {
            if (!File.Exists(PersonalModel)) return 0;
            try
            {
                using (var file = File.OpenRead(PersonalModel))
                using (var reader = new BinaryReader(file))
                {
                    file.Position = 16;
                    uint hidden = reader.ReadUInt32();
                    if (hidden == 0 || hidden > 512) return 0;
                    for (int count = AudioHapticsMix.WaterNames.Length; count >= 6; --count)
                    {
                        long bytes = 8 + count * (hidden + 1L) * sizeof(float);
                        if (file.Length < bytes) continue;
                        file.Position = file.Length - bytes;
                        if (reader.ReadUInt32() == 0x31525457u) return reader.ReadUInt32();
                    }
                    return 0;
                }
            }
            catch (IOException) { return 0; }
            catch (UnauthorizedAccessException) { return 0; }
        }

        private void InitializeSoundTargets()
        {
            updatingSoundTargets = true;
            int index = SoundTarget.SelectedIndex;
            uint mask = TrainedWaterMask();
            int firstWater = SoundClasses.Length - AudioHapticsMix.WaterNames.Length;
            SoundTarget.ItemsSource = SoundClasses.Select((name, i) => new {
                Label = LocalizationManager.Get("Loc_Mix" + name) +
                    (i >= firstWater && (mask & (1u << (i - firstWater))) != 0 ? "  ✓" : "")
            }).ToArray();
            SoundTarget.SelectedIndex = index < 0 ? 3 : index;
            updatingSoundTargets = false;
            RefreshSoundModel();
        }

        private void RefreshSoundModel()
        {
            bool personal = File.Exists(PersonalModel);
            SoundModel.Text = LocalizationManager.Get(personal ? "Loc_MixPersonal" : "Loc_MixOriginal");
            SoundExamples.Text = LocalizationManager.Format("Loc_MixCounts", positiveSounds.Length, negativeSounds.Length);
            SoundPositive.ToolTip = string.Join("\n", positiveSounds);
            SoundNegative.ToolTip = string.Join("\n", negativeSounds);
            TrainSound.IsEnabled = positiveSounds.Length > 0 && negativeSounds.Length > 0 && SoundTarget.SelectedIndex >= 0;
            ActivateSound.IsEnabled = trainedModel != null;
            UndoSound.IsEnabled = File.Exists(PreviousModel);
            StockSound.IsEnabled = personal;
            RefreshClips();
        }

        private MediaPlayer clipPlayer;
        private Button playingButton;

        private void StopClip()
        {
            var player = clipPlayer;
            clipPlayer = null;
            if (player != null) player.Close();
            if (playingButton != null) playingButton.Content = LocalizationManager.Get("Loc_ClipPlay");
            playingButton = null;
        }

        private void PreviewClip(string path, Button button)
        {
            bool stop = button == playingButton;
            StopClip();
            if (stop) return;
            try
            {
                if (!File.Exists(path)) throw new FileNotFoundException(path);
                SoundResult.Text = path;
                var player = new MediaPlayer();
                clipPlayer = player;
                playingButton = button;
                button.Content = LocalizationManager.Get("Loc_ClipStop");
                player.MediaEnded += delegate { if (clipPlayer == player) StopClip(); };
                player.MediaFailed += (s, e) => {
                    if (clipPlayer != player) return;
                    StopClip();
                    SoundResult.Text = e.ErrorException.Message;
                };
                player.Open(new Uri(path, UriKind.Absolute));
                player.Play();
            }
            catch (Exception ex) { StopClip(); SoundResult.Text = ex.Message; }
        }

        private void EditClip(string path, bool positive, bool move)
        {
            var source = positive ? positiveSounds : negativeSounds;
            var target = positive ? negativeSounds : positiveSounds;
            var comparer = StringComparer.OrdinalIgnoreCase;
            if (!source.Contains(path, comparer)) return;
            if (move && !target.Contains(path, comparer))
            {
                if (target.Length >= 64)
                {
                    SoundResult.Text = LocalizationManager.Format("Loc_MixFailed", "limit (64 WAV)");
                    return;
                }
                target = target.Concat(new[] { path }).ToArray();
            }
            source = source.Where(x => !comparer.Equals(x, path)).ToArray();
            positiveSounds = positive ? source : target;
            negativeSounds = positive ? target : source;
            trainedModel = null;
            SoundResult.Text = "";
            RefreshSoundModel();
        }

        private void RefreshClips()
        {
            StopClip();
            ClipRows.Children.Clear();
            foreach (bool positive in new[] { true, false })
            {
                foreach (string path in positive ? positiveSounds : negativeSounds)
                {
                    var row = new DockPanel { Margin = new Thickness(0,2,0,2) };
                    var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right };
                    DockPanel.SetDock(actions, Dock.Right);
                    row.Children.Add(actions);
                    foreach (string key in new[] { "Play", positive ? "ToNo" : "ToYes", "Remove" })
                    {
                        var button = new Button { Style = (Style)FindResource("BtnSecondary"),
                            Margin = new Thickness(4,0,0,0), Content = LocalizationManager.Get("Loc_Clip" + key) };
                        button.Click += delegate {
                            if (key == "Play") PreviewClip(path, button);
                            else EditClip(path, positive, key != "Remove");
                        };
                        actions.Children.Add(button);
                    }
                    row.Children.Add(new TextBlock {
                        Text = (positive ? "＋   " : "−   ") + Path.GetFileName(path), ToolTip = path,
                        Foreground = positive ? Brushes.LightGreen : Brushes.LightSkyBlue,
                        VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis
                    });
                    ClipRows.Children.Add(row);
                }
            }
        }

        private void OnSoundTargetChanged(object sender, SelectionChangedEventArgs e)
        {
            if (updatingSoundTargets || SoundResult == null) return;
            positiveSounds = negativeSounds = new string[0];
            trainedModel = null;
            SoundResult.Text = "";
            RefreshSoundModel();
        }

        private void ChooseSoundFiles(object sender, RoutedEventArgs e)
        {
            var dialog = new OpenFileDialog { Multiselect = true, Filter = "WAV (*.wav)|*.wav",
                Title = ((Button)sender).Content.ToString() };
            StopClip();
            TrainingControls.IsEnabled = false;
            try { if (dialog.ShowDialog(this) != true) return; }
            finally { TrainingControls.IsEnabled = true; }
            if (sender == SoundPositive) positiveSounds = dialog.FileNames;
            else negativeSounds = dialog.FileNames;
            trainedModel = null;
            SoundResult.Text = "";
            RefreshSoundModel();
        }

        private static uint CurrentAudioProcess()
        {
            var session = BridgeSession.ReadActiveSession();
            if (session == null) return 0;
            using (var client = SessionTuningClient.Open(session.Token))
                return client != null && (client.ReadAudioState() & 0xFF) == 2 ? client.ReadAudioProcessId() : 0;
        }

        private const int PositiveKey = 0x5310, NegativeKey = 0x5311;
        private IntPtr soundHandle;
        private HwndSource soundSource;
        private Window recordingBadge;
        private DispatcherTimer badgeTimeout;
        private TextBlock recordingBadgeText;

        [DllImport("user32.dll")]
        private static extern bool RegisterHotKey(IntPtr hwnd, int id, uint modifiers, uint key);
        [DllImport("user32.dll")]
        private static extern bool UnregisterHotKey(IntPtr hwnd, int id);
        [DllImport("user32.dll", EntryPoint = "GetWindowLongW")]
        private static extern int BadgeStyle(IntPtr hwnd, int index);
        [DllImport("user32.dll", EntryPoint = "SetWindowLongW")]
        private static extern int SetBadgeStyle(IntPtr hwnd, int index, int style);

        private void ReleaseSoundKeys()
        {
            if (soundSource == null) return;
            UnregisterHotKey(soundHandle, PositiveKey);
            UnregisterHotKey(soundHandle, NegativeKey);
            if (!soundSource.IsDisposed) soundSource.RemoveHook(SoundKeyMessage);
            soundSource = null;
        }

        private void ChangeSoundKeys(object sender, SelectionChangedEventArgs args)
        {
            var index = ((ComboBox)sender).SelectedIndex;
            ReleaseSoundKeys();
            if (index <= 0 || !IsLoaded || settings?.DeveloperModeEnabled != true) return;
            uint key = index <= 2 ? 0x78u : 0x76u; // F9 or F7
            uint modifiers = 0x4000u | (index == 1 ? 6u : index == 4 ? 2u : 0u); // MOD_NOREPEAT
            soundHandle = new WindowInteropHelper(this).Handle;
            soundSource = HwndSource.FromHwnd(soundHandle);
            soundSource.AddHook(SoundKeyMessage);
            if (!RegisterHotKey(soundHandle, PositiveKey, modifiers, key) ||
                !RegisterHotKey(soundHandle, NegativeKey, modifiers, key + 1))
            {
                ReleaseSoundKeys();
                SoundKeys.SelectedIndex = 0;
                SoundResult.Text = LocalizationManager.Get("Loc_MixKeysBusy");
                return;
            }
            SoundResult.Text = Path.Combine(SoundDirectory, "Recordings");
        }

        private IntPtr SoundKeyMessage(IntPtr hwnd, int msg, IntPtr wp, IntPtr lp, ref bool handled)
        {
            if (msg == 0x0312 && (wp == (IntPtr)PositiveKey || wp == (IntPtr)NegativeKey))
            {
                handled = true;
                if (!windowClosed && settings?.DeveloperModeEnabled == true && TrainingControls.IsEnabled && IsVisible && SoundTarget.SelectedIndex >= 0)
                    RecordExample(wp == (IntPtr)PositiveKey, true);
            }
            return IntPtr.Zero;
        }

        private void HideRecordingBadge()
        {
            if (badgeTimeout != null) badgeTimeout.Stop();
            badgeTimeout = null;
            if (recordingBadge != null) recordingBadge.Close();
            recordingBadge = null;
            recordingBadgeText = null;
        }

        private void ShowRecordingBadge(string message, bool recording, bool error = false, bool reference = false)
        {
            if (windowClosed || settings?.DeveloperModeEnabled != true) return;
            HideRecordingBadge();
            var accent = recording || error ? Brushes.Salmon : Brushes.LightGreen;
            var panel = new StackPanel();
            recordingBadgeText = new TextBlock {
                Text = reference ? "REC  " + message : (recording ? "● REC   " : error ? "!  " : "✓  ") + message,
                Foreground = accent, FontSize = 15, FontWeight = FontWeights.SemiBold,
                MaxWidth = 350, TextWrapping = TextWrapping.Wrap
            };
            panel.Children.Add(recordingBadgeText);
            if (recording && !reference)
            {
                var bar = new ProgressBar { Height = 4, Margin = new Thickness(0,8,0,0),
                    Maximum = 1, Foreground = accent, Background = Brushes.DimGray };
                bar.BeginAnimation(ProgressBar.ValueProperty,
                    new System.Windows.Media.Animation.DoubleAnimation(0, 1, TimeSpan.FromSeconds(2)));
                panel.Children.Add(bar);
            }
            var badge = new Window {
                ShowActivated = false, Topmost = true, ShowInTaskbar = false, Focusable = false,
                WindowStyle = WindowStyle.None, ResizeMode = ResizeMode.NoResize,
                SizeToContent = SizeToContent.WidthAndHeight, AllowsTransparency = true,
                Background = Brushes.Transparent, IsHitTestVisible = false,
                Left = SystemParameters.WorkArea.Left + 22, Top = SystemParameters.WorkArea.Top + 22,
                Content = new Border { Background = new SolidColorBrush(Color.FromArgb(240,26,24,39)),
                    Padding = new Thickness(15,10,15,10), CornerRadius = new CornerRadius(10), Child = panel }
            };
            recordingBadge = badge;
            badge.SourceInitialized += delegate {
                var handle = new WindowInteropHelper(badge).Handle;
                // Transparent to mouse input, tool window, never activate over the game.
                SetBadgeStyle(handle, -20, BadgeStyle(handle, -20) | 0x080000A0);
            };
            badge.Show();
            if (!recording)
            {
                badgeTimeout = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(error ? 2800 : 1400) };
                badgeTimeout.Tick += delegate { HideRecordingBadge(); };
                badgeTimeout.Start();
            }
        }

        private void UpdateRecordingBadge(string message)
        {
            if (recordingBadgeText != null) recordingBadgeText.Text = "REC  " + message;
        }

        private void RecordSoundClick(object sender, RoutedEventArgs e)
        {
            RecordExample(sender == RecordPositive, false);
        }

        private async void RecordExample(bool positive, bool shortcut)
        {
            if (settings?.DeveloperModeEnabled != true || !TrainingControls.IsEnabled || SoundTarget.SelectedIndex < 0) return;
            if (referenceClient != null) {
                ReferenceStatus.Text = LocalizationManager.Get("Loc_ReferenceBusy");
                return;
            }
            StopClip();
            TrainingControls.IsEnabled = false;
            try
            {
                if ((positive ? positiveSounds : negativeSounds).Length >= 64)
                    throw new IOException(LocalizationManager.Format("Loc_MixFailed", "limit (64 WAV)"));
                var pid = CurrentAudioProcess();
                var needGame = LocalizationManager.Get("Loc_MixNeedGame");
                if (pid == 0) throw new IOException(needGame);
                var category = SoundClasses[SoundTarget.SelectedIndex];
                var label = LocalizationManager.Get("Loc_Mix" + category) + (positive ? "  (+)" : "  (−)");
                using (var game = Process.GetProcessById((int)pid))
                {
                    var name = category + (positive ? "-yes-" : "-no-") +
                        DateTime.Now.ToString("yyyyMMdd-HHmmss-fff") + ".wav";
                    string output;
                    if (shortcut)
                    {
                        var folder = Path.Combine(SoundDirectory, "Recordings", category);
                        Directory.CreateDirectory(folder);
                        output = Path.Combine(folder, name);
                    }
                    else
                    {
                        var dialog = new SaveFileDialog {
                            Title = (positive ? RecordPositive : RecordNegative).Content + " · " + game.ProcessName + " (PID " + pid + ")",
                            Filter = "WAV (*.wav)|*.wav", DefaultExt = ".wav", FileName = name
                        };
                        if (dialog.ShowDialog(this) != true) return;
                        output = dialog.FileName;
                        if (File.Exists(output)) throw new IOException(LocalizationManager.Get("Loc_MixNewFile"));
                        for (int i = 3; i > 0; --i)
                        {
                            SoundResult.Text = LocalizationManager.Format("Loc_MixCountdown", i);
                            await Task.Delay(1000);
                        }
                    }
                    if (windowClosed || settings?.DeveloperModeEnabled != true || !IsVisible || game.HasExited || CurrentAudioProcess() != pid)
                        throw new IOException(needGame);
                    SoundResult.Text = LocalizationManager.Get("Loc_MixRecording");
                    var capture = Task.Run(() => CaptureExample(pid, output));
                    ShowRecordingBadge(label, true);
                    await capture;
                    if (positive) positiveSounds = positiveSounds.Concat(new[] { output }).ToArray();
                    else negativeSounds = negativeSounds.Concat(new[] { output }).ToArray();
                    trainedModel = null;
                    SoundResult.Text = output;
                    ShowRecordingBadge(label + "  ·  " + (positive ? positiveSounds.Length : negativeSounds.Length), false);
                }
            }
            catch (Exception ex)
            {
                SoundResult.Text = ex.Message;
                ShowRecordingBadge(ex.Message, false, true);
            }
            finally
            {
                TrainingControls.IsEnabled = true;
                RefreshSoundModel();
            }
        }

        private static void CaptureExample(uint pid, string output)
        {
            var engine = InstallLocator.ResolveEngine();
            if (!File.Exists(engine)) throw new FileNotFoundException(LocalizationManager.Get("Loc_ErrEngineMissing"));
            var info = new ProcessStartInfo(engine, "record-sound " + pid) {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true
            };
            using (var process = Process.Start(info))
            using (var buffer = new MemoryStream())
            {
                var error = process.StandardError.ReadToEndAsync();
                process.StandardOutput.BaseStream.CopyTo(buffer);
                process.WaitForExit();
                if (process.ExitCode != 0 || buffer.Length != 384044)
                    throw new IOException(LocalizationManager.Get("Loc_MixNeedGame") + " " + error.Result.Trim());
                using (var file = new FileStream(output, FileMode.CreateNew, FileAccess.Write))
                    buffer.WriteTo(file);
            }
        }

        private async void TrainSoundClick(object sender, RoutedEventArgs e)
        {
            StopClip();
            TrainingControls.IsEnabled = false;
            trainedModel = null;
            SoundResult.Text = LocalizationManager.Get("Loc_MixBusy");
            try
            {
                var target = SoundClasses[SoundTarget.SelectedIndex].ToLowerInvariant();
                var result = await Task.Run(() => FitSound(target, positiveSounds, negativeSounds));
                trainedModel = result.Item1;
                SoundResult.Text = LocalizationManager.Format(
                    result.Item2[0] == "validation" ? "Loc_MixValidation" : "Loc_MixTraining",
                    result.Item2[1], result.Item2[2]);
            }
            catch (Exception ex)
            {
                SoundResult.Text = LocalizationManager.Format("Loc_MixFailed", ex.Message);
            }
            finally
            {
                TrainingControls.IsEnabled = true;
                RefreshSoundModel();
            }
        }

        private static Tuple<byte[], string[]> FitSound(string target, string[] positive, string[] negative)
        {
            var engine = InstallLocator.ResolveEngine();
            if (!File.Exists(engine)) throw new FileNotFoundException(LocalizationManager.Get("Loc_ErrEngineMissing"));
            var source = File.Exists(PersonalModel) ? PersonalModel :
                Path.Combine(Path.GetDirectoryName(engine), "Data", "haptic-sound-model.asbe");
            var output = Path.Combine(Path.GetTempPath(), Guid.NewGuid().ToString("N") + ".asbe");
            var info = new ProcessStartInfo(engine, "train-sound " + target) {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true,
                RedirectStandardOutput = true, RedirectStandardError = true
            };
            try
            {
                using (var process = Process.Start(info))
                {
                    var stdout = process.StandardOutput.ReadToEndAsync();
                    var stderr = process.StandardError.ReadToEndAsync();
                    using (var input = new StreamWriter(process.StandardInput.BaseStream, new UTF8Encoding(false)))
                    {
                        input.WriteLine(source);
                        input.WriteLine(output);
                        foreach (var file in positive) input.WriteLine("+" + file);
                        foreach (var file in negative) input.WriteLine("-" + file);
                    }
                    process.WaitForExit();
                    var metric = stdout.Result.Trim().Split(' ');
                    if (process.ExitCode != 0 || metric.Length != 3)
                        throw new InvalidDataException(stderr.Result.Trim());
                    return Tuple.Create(File.ReadAllBytes(output), metric);
                }
            }
            finally { if (File.Exists(output)) File.Delete(output); }
        }

        private void ChangeSoundModel(object sender, RoutedEventArgs e)
        {
            try
            {
                Directory.CreateDirectory(SoundDirectory);
                if (sender == StockSound)
                {
                    if (File.Exists(PreviousModel))
                        File.Replace(PersonalModel, PreviousModel, null);
                    else File.Move(PersonalModel, PreviousModel);
                }
                else
                {
                    var bytes = sender == UndoSound ? File.ReadAllBytes(PreviousModel) : trainedModel;
                    if (bytes == null) return;
                    string staging = Path.Combine(SoundDirectory, Guid.NewGuid().ToString("N") + ".tmp");
                    try
                    {
                        File.WriteAllBytes(staging, bytes);
                        if (File.Exists(PersonalModel)) File.Replace(staging, PersonalModel, PreviousModel);
                        else File.Move(staging, PersonalModel);
                    }
                    finally { if (File.Exists(staging)) File.Delete(staging); }
                }
                trainedModel = null;
                InitializeSoundTargets();
                SoundResult.Text = LocalizationManager.Get("Loc_MixSaved");
            }
            catch (Exception ex) { SoundResult.Text = ex.Message; }
            RefreshSoundModel();
        }
    }
}
