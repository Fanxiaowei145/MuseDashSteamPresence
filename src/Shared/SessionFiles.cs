using System;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Threading;

namespace MuseDashSteamPresence
{
    // Shared by the early plugin and regular mod without loading game/Unity types.
    internal static class SessionFiles
    {
        internal static string JoinOrCreate(string root, Process game)
        {
            string id = game.Id + "-" + game.StartTime.ToUniversalTime().Ticks;
            Directory.CreateDirectory(Path.Combine(root, "state"));
            using (var gate = new Mutex(false, @"Local\MuseDashSteamPresence.Session." + id))
            {
                try { gate.WaitOne(); } catch (AbandonedMutexException) {}
                try
                {
                    string path = Path.Combine(root, "state", "launch-" + id + ".txt");
                    Guid existing;
                    if (File.Exists(path) && Guid.TryParseExact(File.ReadAllText(path).Trim(), "N", out existing)) return existing.ToString("N");
                    string session = Guid.NewGuid().ToString("N");
                    AtomicWrite(path, session);
                    return session;
                }
                finally { gate.ReleaseMutex(); }
            }
        }
        internal static bool NativeController(string root, out string linuxPath)
        {
            linuxPath = null;
            try
            {
                string install = Environment.GetEnvironmentVariable("STEAM_COMPAT_INSTALL_PATH");
                string client = Environment.GetEnvironmentVariable("STEAM_COMPAT_CLIENT_INSTALL_PATH");
                if (String.IsNullOrEmpty(install) || String.IsNullOrEmpty(client)) return false;
                // Wine cannot reliably resolve the Unix path in File.Exists;
                // check the same folder through the game's Windows path instead.
                if (!File.Exists(Path.Combine(root, "PresenceController.bin"))) return false;
                linuxPath = install.TrimEnd('/') + "/UserData/MuseDashSteamPresence/PresenceController.bin";
                return true;
            }
            catch { return false; }
        }
        internal static Process EnsureController(string root, string session, Process game)
        {
            string linuxPath;
            if (NativeController(root, out linuxPath))
            {
                // Proton/Wine: the helper is a native Linux executable. Launch
                // it through Wine's start.exe /unix and return the game process
                // as a liveness sentinel for callers that track HasExited.
                string arguments = "/unix \"" + linuxPath.Replace("\"", "") + "\" " +
                    game.Id + " " + game.StartTime.ToUniversalTime().Ticks + " " + session;
                Process.Start(new ProcessStartInfo {
                    FileName = "C:\\windows\\system32\\start.exe",
                    Arguments = arguments,
                    WorkingDirectory = root, UseShellExecute = false, CreateNoWindow = true,
                    WindowStyle = ProcessWindowStyle.Hidden
                });
                // The native controller enforces a per-session file lock; a
                // duplicate early/regular launch exits harmlessly.
                return Process.GetProcessById(game.Id);
            }
            using (var gate = new Mutex(false, @"Local\MuseDashSteamPresence.Start." + session))
            {
                try { gate.WaitOne(); } catch (AbandonedMutexException) {}
                try
                {
                    string path = Path.Combine(root, "state", session + ".controller");
                    string exe = Path.Combine(root, "PresenceController.exe");
                    try
                    {
                        var saved = File.ReadAllLines(path);
                        var active = Process.GetProcessById(Int32.Parse(saved[0]));
                        if (!active.HasExited && active.StartTime.ToUniversalTime().Ticks == Int64.Parse(saved[1]) &&
                            String.Equals(active.MainModule.FileName, exe, StringComparison.OrdinalIgnoreCase)) return active;
                        active.Dispose();
                    }
                    catch {}
                    var process = Process.Start(new ProcessStartInfo {
                        FileName = exe,
                        Arguments = game.Id + " " + game.StartTime.ToUniversalTime().Ticks + " " + session,
                        WorkingDirectory = root, UseShellExecute = false, CreateNoWindow = true,
                        WindowStyle = ProcessWindowStyle.Hidden
                    });
                    AtomicWrite(path, process.Id + "\n" + process.StartTime.ToUniversalTime().Ticks);
                    return process;
                }
                finally { gate.ReleaseMutex(); }
            }
        }
        internal static void WriteRequest(string stem, bool playing, string song, string author)
        {
            string request = Guid.NewGuid().ToString("N") + "\n" + Environment.TickCount64 + "\n" +
                Convert.ToBase64String(Encoding.UTF8.GetBytes(playing ? song : "")) + "\n" +
                Convert.ToBase64String(Encoding.UTF8.GetBytes(playing ? author : "")) + "\n" + (playing ? "playing" : "selecting");
            AtomicWrite(stem + ".request", request);
        }
        internal static void AtomicWrite(string path, string text)
        {
            string temp = path + ".tmp";
            File.WriteAllText(temp, text, Encoding.UTF8);
            if (File.Exists(path)) File.Replace(temp, path, null);
            else File.Move(temp, path);
        }
    }
}
