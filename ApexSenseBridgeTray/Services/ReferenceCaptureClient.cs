using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.MemoryMappedFiles;
using System.Threading;
using System.Text;
using System.Web.Script.Serialization;

namespace ApexSenseBridgeTray.Services
{
    internal static class ReferenceHotkeyPolicy
    {
        internal static bool MayStart(uint armedPid, uint foregroundPid, DateTime now, DateTime expires, bool valid, bool available)
        {
            return armedPid != 0 && armedPid == foregroundPid && now < expires && valid && available;
        }

        internal static void SaveAnnotation(string directory, string token, uint captureId, string text)
        {
            if (string.IsNullOrWhiteSpace(text) || text.Length > 500) throw new ArgumentException("Label must contain 1-500 characters.");
            if (string.IsNullOrEmpty(token) || token.Length != 32 ||
                token.Trim("0123456789abcdefABCDEF".ToCharArray()).Length != 0 || captureId == 0)
                throw new ArgumentException("Invalid capture id.");
            string expected = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "ApexSenseBridge", "Recordings", "DualSenseReference",
                token + "-" + captureId.ToString(CultureInfo.InvariantCulture));
            if (!string.Equals(Path.GetFullPath(directory), Path.GetFullPath(expected), StringComparison.OrdinalIgnoreCase) ||
                !File.Exists(Path.Combine(expected, "manifest.json")))
                throw new IOException("Capture folder is unavailable.");
            // Refuse reparse points along the capture path; never follow a replaced folder.
            for (var parent = new DirectoryInfo(expected); parent != null; parent = parent.Parent)
                if ((parent.Attributes & FileAttributes.ReparsePoint) != 0)
                    throw new IOException("Capture folder is a reparse point.");
            var payload = new JavaScriptSerializer().Serialize(new { version = 1, label = text, source = "manual", annotated_utc = DateTime.UtcNow.ToString("o") });
            using (var stream = new FileStream(Path.Combine(expected, "annotation.json"), FileMode.CreateNew, FileAccess.Write, FileShare.None))
            using (var writer = new StreamWriter(stream, new UTF8Encoding(false))) writer.Write(payload);
        }
    }

    internal enum ReferencePhase : uint { Idle, Starting, Recording, Saving, Complete, Failed, Cancelled }

    internal sealed class ReferenceCaptureClient : IDisposable
    {
        private const uint Magic = 0x52425341;
        private const int Size = 64;
        private readonly MemoryMappedFile mapping;
        private readonly MemoryMappedViewAccessor view;
        private readonly uint ownerPid;
        internal string Token { get; private set; }

        internal sealed class Status
        {
            public uint Ack, CaptureId, ElapsedMs, Result;
            public ReferencePhase Phase;
        }

        private ReferenceCaptureClient(string token, MemoryMappedFile mapping,
                                       MemoryMappedViewAccessor view, uint ownerPid)
        {
            Token = token; this.mapping = mapping; this.view = view; this.ownerPid = ownerPid;
        }

        internal static ReferenceCaptureClient Open(string token)
        {
            if (string.IsNullOrEmpty(token) || token.Length != 32 ||
                token.Trim("0123456789abcdefABCDEF".ToCharArray()).Length != 0) return null;
            MemoryMappedFile mm = null;
            MemoryMappedViewAccessor view = null;
            try
            {
                mm = MemoryMappedFile.OpenExisting("Local\\ApexSenseBridge.Session." + token + ".Reference",
                    MemoryMappedFileRights.ReadWrite);
                view = mm.CreateViewAccessor(0, Size, MemoryMappedFileAccess.ReadWrite);
                uint pid;
                using (var owner = Process.GetCurrentProcess()) pid = (uint)owner.Id;
                if (view.ReadUInt32(0) != Magic || view.ReadUInt32(4) != 1 || view.ReadUInt32(8) != pid)
                    return null;
                var client = new ReferenceCaptureClient(token, mm, view, pid);
                mm = null; view = null;
                return client;
            }
            catch { return null; }
            finally
            {
                if (view != null) view.Dispose();
                if (mm != null) mm.Dispose();
            }
        }

        internal string DirectoryFor(uint captureId)
        {
            return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "ApexSenseBridge", "Recordings", "DualSenseReference",
                Token + "-" + captureId.ToString(CultureInfo.InvariantCulture));
        }

        internal Status Read()
        {
            for (int attempts = 0; attempts < 3; attempts++)
            {
                uint sequence = view.ReadUInt32(40);
                if ((sequence & 1u) != 0) continue;
                Thread.MemoryBarrier();
                var status = new Status { Ack = view.ReadUInt32(44), CaptureId = view.ReadUInt32(48),
                    Phase = (ReferencePhase)view.ReadUInt32(52), ElapsedMs = view.ReadUInt32(56),
                    Result = view.ReadUInt32(60) };
                Thread.MemoryBarrier();
                if (sequence == view.ReadUInt32(40)) return status;
            }
            return null;
        }

        internal bool Start(uint pid, uint seconds, ulong creationFileTime, out uint id)
        {
            id = 0;
            if (pid == 0 || seconds < 1 || seconds > 60 || creationFileTime == 0) return false;
            var status = Read();
            if (status == null || status.Ack != view.ReadUInt32(12) ||
                status.Phase == ReferencePhase.Starting || status.Phase == ReferencePhase.Recording ||
                status.Phase == ReferencePhase.Saving) return false;
            return Submit(1, pid, seconds, creationFileTime, out id);
        }

        internal bool Stop(out uint id) { return Submit(2, 0, 0, 0, out id); }

        private bool Submit(uint command, uint pid, uint seconds, ulong creationFileTime, out uint id)
        {
            id = 0;
            // Keep the handshake independent from continuous tuning commands.
            using (var mutex = new Mutex(false, "Local\\ApexSenseBridge.Session." + Token + ".Reference.Lock"))
            {
                try { if (!mutex.WaitOne(100)) return false; }
                catch (AbandonedMutexException) { }
                try
                {
                    if (view.ReadUInt32(8) != ownerPid) return false;
                    uint odd = unchecked((view.ReadUInt32(12) & ~1u) + 1u);
                    if (odd == uint.MaxValue) odd = 1;
                    view.Write(12, odd);
                    Thread.MemoryBarrier();
                    view.Write(16, command);
                    view.Write(20, ownerPid);
                    view.Write(24, pid);
                    view.Write(28, seconds);
                    view.Write(32, (uint)creationFileTime);
                    view.Write(36, (uint)(creationFileTime >> 32));
                    Thread.MemoryBarrier();
                    id = odd + 1u;
                    view.Write(12, id);
                    return true;
                }
                finally { mutex.ReleaseMutex(); }
            }
        }

        public void Dispose()
        {
            view.Dispose();
            mapping.Dispose();
        }
    }
}
