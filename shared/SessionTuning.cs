using System;
using System.IO;
using System.IO.MemoryMappedFiles;
using System.Threading;

namespace ApexSenseBridge.Common
{
    internal sealed class SessionTuningChange
    {
        public bool? AudioHaptics { get; set; }
        public uint? AudioHapticsProcessId { get; set; }
        public uint? AudioHapticsStrengthPercent { get; set; }
        public int[] AudioHapticsMix { get; set; }
        public int[] AudioHapticsWater { get; set; }
        public uint? AudioHapticsDelayMs { get; set; }
        public bool? AudioHapticsKeepGameVibration { get; set; }
        public bool? AudioHapticsTriggersEnabled { get; set; }
        public uint? AudioHapticsTriggerStrengthPercent { get; set; }
        public bool? AudioHapticsTriggersPressedOnly { get; set; }
        public uint? AudioHapticsTriggerSide { get; set; }
        public uint? TriggerStrengthPercent { get; set; }
        public uint? VibrationStrengthPercent { get; set; }
        public bool? GripMute { get; set; }
        public bool? TriggerEffectsOff { get; set; }
        public uint? TouchpadProfile { get; set; }
        public uint? ApexProfileSlot { get; set; }
        public uint? TouchpadStickMode { get; set; }
        public uint? TouchpadStickButtons { get; set; }
        // true = press/toggle activation, false/null = hold modifier button(s).
        public bool? TouchpadStickToggle { get; set; }
    }

    internal sealed class SessionTuningState
    {
        public uint RequestSequence { get; set; }
        public uint TriggerStrengthPercent { get; set; }
        public uint VibrationStrengthPercent { get; set; }
        public bool GripMute { get; set; }
        public bool TriggerEffectsOff { get; set; }
        public uint TouchpadProfile { get; set; }
        public uint? ApexProfileSlot { get; set; }
        public uint TouchpadStickMode { get; set; }
        public uint TouchpadStickButtons { get; set; }
        public uint SampleRateHz { get; set; }
        public uint ControllerModel { get; set; }
    }

    internal sealed class SessionTuningClient : IDisposable
    {
        private const uint Magic = 0x54425341;
        private const uint Version = 1;
        private const uint Keep = 0xFFFFFFFFu;
        private const uint NoSlot = 0xFFu;
        private const int BlockSize = 128;
        private const int RequestOffset = 8;
        private const int AppliedOffset = 40;
        private const int WriterTimeoutMilliseconds = 250;
        private const int ReadAttempts = 8;

        private readonly MemoryMappedFile mapping;
        private readonly MemoryMappedViewAccessor view;
        private readonly string token;
        private bool disposed;

        private SessionTuningClient(string token, MemoryMappedFile mapping, MemoryMappedViewAccessor view)
        {
            this.token = token;
            this.mapping = mapping;
            this.view = view;
        }

        internal static string MappingName(string token)
        {
            return "Local\\ApexSenseBridge.Session." + token + ".Tuning";
        }

        internal static string WriterLockName(string token)
        {
            return "Local\\ApexSenseBridge.Session." + token + ".Tuning.Lock";
        }

        public static SessionTuningClient Open(string token)
        {
            if (token == null || token.Length != 32) return null;
            MemoryMappedFile mapping = null;
            try
            {
                mapping = MemoryMappedFile.OpenExisting(MappingName(token), MemoryMappedFileRights.ReadWrite);
                var view = mapping.CreateViewAccessor(0, 0, MemoryMappedFileAccess.ReadWrite);
                if (view.ReadUInt32(0) != Magic || view.ReadUInt32(4) != Version)
                {
                    view.Dispose();
                    mapping.Dispose();
                    return null;
                }
                return new SessionTuningClient(token, mapping, view);
            }
            catch (FileNotFoundException) { if (mapping != null) mapping.Dispose(); return null; }
            catch (UnauthorizedAccessException) { if (mapping != null) mapping.Dispose(); return null; }
            catch (IOException) { if (mapping != null) mapping.Dispose(); return null; }
        }

        public bool Submit(SessionTuningChange change)
        {
            if (change == null) throw new ArgumentNullException("change");
            if (disposed) return false;
            using (var writerLock = new Mutex(false, WriterLockName(token)))
            {
                try
                {
                    if (!writerLock.WaitOne(WriterTimeoutMilliseconds)) return false;
                }
                catch (AbandonedMutexException) { }
                try
                {
                    var current = view.ReadUInt32(RequestOffset);
                    var odd = (current & ~1u) + 1u;
                    view.Write(RequestOffset, odd);
                    Thread.MemoryBarrier();
                    view.Write(RequestOffset + 4, change.TriggerStrengthPercent ?? Keep);
                    view.Write(RequestOffset + 8, change.VibrationStrengthPercent ?? Keep);
                    view.Write(RequestOffset + 12, FlagValue(change.GripMute));
                    view.Write(RequestOffset + 16, FlagValue(change.TriggerEffectsOff));
                    view.Write(RequestOffset + 20, change.TouchpadProfile ?? Keep);
                    view.Write(RequestOffset + 24, change.ApexProfileSlot ?? Keep);
                    uint touchpadStickConfig = Keep;
                    if (change.TouchpadStickMode.HasValue && change.TouchpadStickButtons.HasValue)
                    {
                        touchpadStickConfig = 0x80000000u |
                            ((change.TouchpadStickMode.Value & 0xFFu) << 16) |
                            (change.TouchpadStickButtons.Value & 0xFFu) |
                            (change.TouchpadStickToggle == true ? 0x100u : 0u);
                    }
                    view.Write(RequestOffset + 28, touchpadStickConfig);
                    // Reserved space after the existing applied state. The same
                    // sequence protects the new audio request and existing fields.
                    view.Write(88, FlagValue(change.AudioHaptics));
                    view.Write(92, change.AudioHapticsProcessId ?? Keep);
                    view.Write(96, change.AudioHapticsStrengthPercent ?? Keep);
                    view.Write(100, change.AudioHapticsDelayMs ?? Keep);
                    var mix = change.AudioHapticsMix;
                    view.Write(104, mix != null && mix.Length == 17 ? (uint)Math.Max(0, Math.Min(100, mix[16])) : Keep);
                    uint audioConfig = FlagValue(change.AudioHapticsKeepGameVibration);
                    // The running engine advertises the packed optional trigger
                    // settings. Older engines continue to receive a plain 0/1.
                    if ((view.ReadUInt32(112) & 0x200u) != 0 &&
                        change.AudioHapticsKeepGameVibration.HasValue &&
                        change.AudioHapticsTriggersEnabled.HasValue &&
                        change.AudioHapticsTriggerStrengthPercent.HasValue)
                    {
                        audioConfig = 0x80000000u |
                            (change.AudioHapticsKeepGameVibration.Value ? 1u : 0u) |
                            (change.AudioHapticsTriggersEnabled.Value ? 2u : 0u) |
                            (change.AudioHapticsTriggersPressedOnly == true ? 4u : 0u) |
                            (Math.Min(change.AudioHapticsTriggerSide ?? 0u, 2u) << 4) |
                            (Math.Min(change.AudioHapticsTriggerStrengthPercent.Value, 100u) << 8);
                    }
                    // Older engines only expose the original 128-byte view.
                    if (mix != null && mix.Length == 17 && audioConfig != Keep &&
                        (view.ReadUInt32(112) & 0x400u) != 0 && view.Capacity >= BlockSize + 64)
                    {
                        for (int i = 0; i < 16; ++i) view.Write(BlockSize + i * 4, mix[i]);
                        audioConfig |= 0x40000000u;
                        var water = change.AudioHapticsWater;
                        if (water != null && (water.Length == 24 || water.Length == 56) && view.Capacity >= 288 &&
                            (view.ReadUInt32(112) & 0x800u) != 0)
                        {
                            for (int i = 0; i < Math.Min(water.Length, view.Capacity >= 416 ? 56 : 24); ++i) view.Write(192 + i * 4, water[i]);
                            audioConfig |= 0x20000000u;
                        }
                    }
                    view.Write(108, audioConfig);
                    Thread.MemoryBarrier();
                    view.Write(RequestOffset, odd + 1u);
                    return true;
                }
                finally { writerLock.ReleaseMutex(); }
            }
        }

        public uint ReadAudioState() { return disposed ? 0u : view.ReadUInt32(112); }
        public uint ReadAudioProcessId() { return disposed ? 0u : view.ReadUInt32(116); }
        public uint ReadAudioCapturedFrames() { return disposed ? 0u : view.ReadUInt32(120); }
        public uint ReadAudioOutputBlocks() { return disposed ? 0u : view.ReadUInt32(124); }

        public SessionTuningState ReadApplied()
        {
            if (disposed) return null;
            for (var attempt = 0; attempt < ReadAttempts; attempt++)
            {
                var before = view.ReadUInt32(AppliedOffset);
                if ((before & 1u) != 0u) { Thread.Yield(); continue; }
                Thread.MemoryBarrier();
                var state = new SessionTuningState
                {
                    RequestSequence = view.ReadUInt32(AppliedOffset + 4),
                    TriggerStrengthPercent = view.ReadUInt32(AppliedOffset + 8),
                    VibrationStrengthPercent = view.ReadUInt32(AppliedOffset + 12),
                    GripMute = view.ReadUInt32(AppliedOffset + 16) == 1u,
                    TriggerEffectsOff = view.ReadUInt32(AppliedOffset + 20) == 1u,
                    TouchpadProfile = view.ReadUInt32(AppliedOffset + 24),
                    SampleRateHz = view.ReadUInt32(AppliedOffset + 32),
                    ControllerModel = view.ReadUInt32(AppliedOffset + 36)
                };
                state.TouchpadStickMode = view.ReadUInt32(AppliedOffset + 40);
                state.TouchpadStickButtons = view.ReadUInt32(AppliedOffset + 44);
                var slot = view.ReadUInt32(AppliedOffset + 28);
                state.ApexProfileSlot = slot == NoSlot ? (uint?)null : slot;
                Thread.MemoryBarrier();
                if (view.ReadUInt32(AppliedOffset) == before && before != 0u) return state;
                if (before == 0u) return null;
            }
            return null;
        }

        public void Dispose()
        {
            if (disposed) return;
            disposed = true;
            view.Dispose();
            mapping.Dispose();
        }

        private static uint FlagValue(bool? value)
        {
            if (!value.HasValue) return Keep;
            return value.Value ? 1u : 0u;
        }
    }
}
