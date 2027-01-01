using ApexSenseBridgeTray.Models;
using System.Windows;

namespace ApexSenseBridgeTray
{
    public partial class GameListWindow
    {
        private void UpdateAudioTabVisibility()
        {
            if (SettingsSoundTab == null) return;
            bool show = TraySettings.ShowAudioHapticsTab(lastControllerStatus, SettingsSoundTab.Visibility == Visibility.Visible);
            var visibility = show ? Visibility.Visible : Visibility.Collapsed;
            if (SettingsSoundTab.Visibility == visibility) return;
            if (!show && SettingsSoundTab.IsChecked == true && SettingsGeneralTab != null)
                SettingsGeneralTab.IsChecked = true;
            SettingsSoundTab.Visibility = visibility;
            if (!show && SettingsSound != null) SettingsSound.Visibility = Visibility.Collapsed;
        }
    }
}
