using System;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;

namespace ApexSenseBridgeTray.Common
{
    internal static class WindowChromeSupport
    {
        [StructLayout(LayoutKind.Sequential)]
        private struct NativePoint
        {
            public int X, Y;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct MinMaxInfo
        {
            public NativePoint Reserved, MaxSize, MaxPosition, MinTrackSize, MaxTrackSize;
        }

        public static void ConstrainMaximizedToWorkArea(Window window)
        {
            window.SourceInitialized += (s, e) =>
            {
                var source = PresentationSource.FromVisual(window) as HwndSource;
                if (source != null)
                    source.AddHook((IntPtr hwnd, int message, IntPtr wParam, IntPtr lParam, ref bool handled) =>
                        ApplyMaximizedWorkArea(window, hwnd, message, lParam, ref handled));
            };
        }

        private static IntPtr ApplyMaximizedWorkArea(Window window, IntPtr hwnd, int message,
                                                     IntPtr lParam, ref bool handled)
        {
            const int WM_GETMINMAXINFO = 0x0024;
            if (message != WM_GETMINMAXINFO || lParam == IntPtr.Zero) return IntPtr.Zero;

            var monitor = System.Windows.Forms.Screen.FromHandle(hwnd);
            var work = monitor.WorkingArea;
            var bounds = monitor.Bounds;
            var info = (MinMaxInfo)Marshal.PtrToStructure(lParam, typeof(MinMaxInfo));
            info.MaxPosition = new NativePoint { X = work.Left - bounds.Left, Y = work.Top - bounds.Top };
            info.MaxSize = new NativePoint { X = work.Width, Y = work.Height };
            // Handling this message also takes over the native minimum tracking size.
            var source = HwndSource.FromHwnd(hwnd);
            if (source != null && source.CompositionTarget != null)
            {
                var dpi = source.CompositionTarget.TransformToDevice;
                info.MinTrackSize.X = Math.Max(info.MinTrackSize.X, (int)Math.Ceiling(window.MinWidth * dpi.M11));
                info.MinTrackSize.Y = Math.Max(info.MinTrackSize.Y, (int)Math.Ceiling(window.MinHeight * dpi.M22));
            }
            Marshal.StructureToPtr(info, lParam, false);
            handled = true;
            return IntPtr.Zero;
        }
    }
}
