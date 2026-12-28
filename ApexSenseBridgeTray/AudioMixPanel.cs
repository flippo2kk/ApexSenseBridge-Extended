using ApexSenseBridgeTray.Models;
using System;
using System.Collections.Generic;
using System.Linq;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace ApexSenseBridgeTray
{
    public sealed class AudioMixPanel : StackPanel
    {
        private readonly List<Slider> sliders = new List<Slider>();
        private readonly List<FrameworkElement> navigation = new List<FrameworkElement>();
        private readonly Slider[] waterSliders = new Slider[4];
        private readonly Button[] waterButtons = new Button[AudioHapticsMix.EffectNames.Length];
        private int[] waterValues = new AudioHapticsMix().Water;
        private int waterIndex;
        private bool updating;
        internal IEnumerable<FrameworkElement> Navigation { get { return navigation; } }
        internal event Action Changed;

        public AudioMixPanel()
        {
            var body = new StackPanel { Visibility = Visibility.Collapsed };
            var water = new StackPanel { Visibility = Visibility.Collapsed };
            var headings = new WrapPanel();
            Children.Add(headings);
            AddButton(headings, "Mixer", () => TogglePanel(body, water));
            AddButton(headings, "WaterSettings", () => TogglePanel(water, body));
            Children.Add(body);
            Children.Add(water);
            var presets = new WrapPanel();
            body.Children.Add(presets);
            AddButton(presets, "Default", () => Preset(new AudioHapticsMix().Values));
            AddButton(presets, "Shooter", () => Preset(new[] { 95,125,75,165,135,45,65,110,110,0,120,105,130,90,1,80,40 }));
            AddButton(presets, "Racing", () => Preset(new[] { 85,110,50,45,15,170,75,115,75,20,145,85,70,50,5,50,10 }));
            AddButton(presets, "Adventure", () => Preset(new[] { 130,125,125,90,140,70,145,85,95,5,105,110,100,115,2,70,95 }));
            AddButton(presets, "Quiet", () => Preset(new[] { 75,85,45,90,55,20,35,55,155,0,75,70,55,45,4,60,25 }));
            BuildCustomPresets(body);
            Label(body, "Hint", 12);
            var names = AudioHapticsMix.Names;
            for (int i = 0; i < names.Length; ++i)
            {
                if (i == 0 || i == 7 || i == 10 || i == 14)
                    Label(body, i == 0 ? "Events" : i == 7 ? "Response" : i == 10 ? "Bands" : "Timing", 15);
                var row = new DockPanel { Margin = new Thickness(0, 3, 0, 3) };
                body.Children.Add(row);
                var label = Label(row, names[i], 13);
                label.Width = 155;
                label.Margin = new Thickness(0, 0, 8, 0);
                var value = new TextBlock { Width = 70, TextAlignment = TextAlignment.Right };
                value.SetResourceReference(StyleProperty, "ValueLabel");
                DockPanel.SetDock(value, Dock.Right);
                row.Children.Add(value);
                var slider = new Slider {
                    Minimum = AudioHapticsMix.Minimum[i], Maximum = AudioHapticsMix.Maximum[i],
                    TickFrequency = i == 14 ? 1 : 5, IsSnapToTickEnabled = true, MinHeight = 24
                };
                slider.SetResourceReference(StyleProperty, "EffectSlider");
                slider.SetResourceReference(AutomationProperties.NameProperty, "Loc_Mix" + names[i]);
                int index = i;
                Action display = () => value.Text = index == 14
                    ? Common.LocalizationManager.Format("Loc_AudioHapticsMilliseconds", (int)slider.Value)
                    : (int)slider.Value + (index == 15 ? " Hz" : "%");
                slider.ValueChanged += (sender, args) => { display(); if (!updating) Changed?.Invoke(); };
                display();
                sliders.Add(slider);
                navigation.Add(slider);
                row.Children.Add(slider);
            }
            BuildWaterPanel(water);
            LoadMix(null);
        }

        private void BuildCustomPresets(Panel body)
        {
            Label(body, "Custom", 13);
            var row = new WrapPanel();
            body.Children.Add(row);
            var name = new TextBox { Width = 180, MaxLength = 48, Padding = new Thickness(6),
                VerticalContentAlignment = VerticalAlignment.Center, Margin = new Thickness(0,3,6,6) };
            row.Children.Add(name);
            var list = new WrapPanel();
            body.Children.Add(list);
            var status = new TextBlock { TextWrapping = TextWrapping.Wrap, Foreground = System.Windows.Media.Brushes.LightBlue };
            body.Children.Add(status);
            string folder = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "ApexSenseBridge", "AudioPresets");
            var entries = new Dictionary<string,string>(StringComparer.OrdinalIgnoreCase);
            Action reload = null;
            reload = () => {
                foreach (FrameworkElement old in list.Children) navigation.Remove(old);
                list.Children.Clear();
                entries.Clear();
                if (!Directory.Exists(folder)) return;
                foreach (string file in Directory.GetFiles(folder, "*.asbmix").OrderBy(x => x))
                {
                    var title = File.ReadLines(file).FirstOrDefault();
                    if (string.IsNullOrWhiteSpace(title)) continue;
                    entries[title] = file;
                    var button = AddButton(list, "Custom", () => {
                        try
                        {
                            var lines = File.ReadAllLines(file);
                            var mix = new AudioHapticsMix {
                                Values = lines[1].Split(',').Select(int.Parse).ToArray(),
                                Water = lines[2].Split(',').Select(int.Parse).ToArray()
                            };
                            if (mix.Values.Length != sliders.Count || mix.Water.Length != waterValues.Length)
                                throw new InvalidDataException();
                            LoadMix(mix);
                            name.Text = title;
                            status.Text = "✓ " + title;
                            Changed?.Invoke();
                        }
                        catch (Exception ex) { status.Text = ex.Message; }
                    });
                    button.Content = title;
                }
            };
            Action<bool> change = remove => {
                try
                {
                    string title = name.Text.Trim();
                    if (title.Length == 0) { name.Focus(); return; }
                    reload();
                    string path;
                    bool exists = entries.TryGetValue(title, out path);
                    if (remove && !exists) return;
                    if (exists && MessageBox.Show(Window.GetWindow(this), title + " — " +
                        Common.LocalizationManager.Get(remove ? "Loc_MixDeletePreset" : "Loc_MixReplacePreset") + "?",
                        Common.LocalizationManager.Get("Loc_MixCustom"), MessageBoxButton.YesNo,
                        MessageBoxImage.Question, MessageBoxResult.No) != MessageBoxResult.Yes) return;
                    if (remove) { File.Delete(path); name.Clear(); }
                    else
                    {
                        Directory.CreateDirectory(folder);
                        var mix = ReadMix();
                        string temp = Path.Combine(folder, Guid.NewGuid().ToString("N") + ".tmp");
                        File.WriteAllLines(temp, new[] { title, string.Join(",", mix.Values), string.Join(",", mix.Water) });
                        if (exists) File.Replace(temp, path, null);
                        else File.Move(temp, Path.ChangeExtension(temp, ".asbmix"));
                    }
                    reload();
                    status.Text = remove ? "" : "✓ " + title;
                }
                catch (Exception ex) { status.Text = ex.Message; }
            };
            AddButton(row, "SavePreset", () => change(false));
            AddButton(row, "DeletePreset", () => change(true));
            body.IsVisibleChanged += delegate {
                if (body.IsVisible) try { reload(); } catch (Exception ex) { status.Text = ex.Message; }
            };
        }

        private static void TogglePanel(StackPanel panel, StackPanel other)
        {
            other.Visibility = Visibility.Collapsed;
            panel.Visibility = panel.Visibility == Visibility.Visible ? Visibility.Collapsed : Visibility.Visible;
        }

        private void BuildWaterPanel(StackPanel panel)
        {
            var choices = new WrapPanel();
            panel.Children.Add(choices);
            for (int i = 0; i < waterButtons.Length; ++i)
            {
                int index = i;
                waterButtons[index] = AddButton(choices, AudioHapticsMix.EffectNames[index], () => SelectWater(index));
            }
            Label(panel, "WaterHint", 12);
            var fields = new[] { "WaterGain", "WaterFrequency", "WaterDuration", "WaterThreshold" };
            for (int i = 0; i < fields.Length; ++i)
            {
                int field = i;
                var row = new DockPanel();
                panel.Children.Add(row);
                var value = new TextBlock { VerticalAlignment = VerticalAlignment.Center };
                value.SetResourceReference(StyleProperty, "ValueLabel");
                DockPanel.SetDock(value, Dock.Right);
                row.Children.Add(value);
                Label(row, fields[i], 13);
                var slider = new Slider {
                    Minimum = AudioHapticsMix.WaterMinimum[i], Maximum = AudioHapticsMix.WaterMaximum[i],
                    TickFrequency = i == 2 ? 50 : 5, IsSnapToTickEnabled = true, MinHeight = 24
                };
                slider.SetResourceReference(StyleProperty, "EffectSlider");
                slider.SetResourceReference(AutomationProperties.NameProperty, "Loc_Mix" + fields[i]);
                Action display = () => value.Text = field == 2
                    ? Common.LocalizationManager.Format("Loc_AudioHapticsMilliseconds", (int)slider.Value)
                    : (int)slider.Value + (field == 1 ? " Hz" : "%");
                slider.ValueChanged += (sender, args) => {
                    display();
                    if (updating) return;
                    waterValues[waterIndex * waterSliders.Length + field] = (int)slider.Value;
                    Changed?.Invoke();
                };
                display();
                waterSliders[i] = slider;
                navigation.Add(slider);
                panel.Children.Add(slider);
            }
            AddButton(panel, "WaterReset", () => {
                var defaults = new AudioHapticsMix().Water;
                int start = waterIndex * waterSliders.Length;
                Array.Copy(defaults, start, waterValues, start, waterSliders.Length);
                SelectWater(waterIndex);
                Changed?.Invoke();
            }).HorizontalAlignment = HorizontalAlignment.Left;
        }

        private void SelectWater(int index)
        {
            updating = true;
            waterIndex = index;
            for (int i = 0; i < waterButtons.Length; ++i)
            {
                if (index == i) waterButtons[i].SetResourceReference(Control.BorderBrushProperty, "SettingsAccent");
                else waterButtons[i].ClearValue(Control.BorderBrushProperty);
            }
            waterSliders[2].Minimum = index >= 6 ? 20 : 100;
            waterSliders[2].TickFrequency = index >= 6 ? 10 : 50;
            waterSliders[1].TickFrequency = index >= 6 ? 1 : 5;
            for (int i = 0; i < waterSliders.Length; ++i)
                waterSliders[i].Value = waterValues[index * waterSliders.Length + i];
            updating = false;
        }

        private Button AddButton(Panel panel, string name, Action action)
        {
            var button = new Button { Margin = new Thickness(0, 3, 6, 6) };
            button.SetResourceReference(StyleProperty, "BtnSecondary");
            button.SetResourceReference(Button.ContentProperty, "Loc_Mix" + name);
            button.Click += (sender, e) => action();
            navigation.Add(button);
            panel.Children.Add(button);
            return button;
        }

        private static TextBlock Label(Panel parent, string name, double size)
        {
            var label = new TextBlock { FontSize = size, TextWrapping = TextWrapping.Wrap,
                VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 8, 0, 5) };
            label.SetResourceReference(StyleProperty, "RowLabel");
            label.SetResourceReference(TextBlock.TextProperty, "Loc_Mix" + name);
            if (size == 15) label.FontWeight = FontWeights.SemiBold;
            if (size == 12) label.Opacity = 0.8;
            parent.Children.Add(label);
            return label;
        }

        private void Preset(int[] values)
        {
            LoadMix(new AudioHapticsMix { Values = values, Water = waterValues });
            Changed?.Invoke();
        }

        internal void LoadMix(AudioHapticsMix mix)
        {
            updating = true;
            var bounded = mix?.Clone() ?? new AudioHapticsMix();
            for (int i = 0; i < sliders.Count; ++i) sliders[i].Value = bounded.Values[i];
            waterValues = bounded.Water;
            SelectWater(waterIndex);
        }

        internal AudioHapticsMix ReadMix()
        {
            return new AudioHapticsMix { Values = sliders.Select(s => (int)s.Value).ToArray(), Water = (int[])waterValues.Clone() };
        }
    }
}
