using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;

namespace BMVR.Launcher.Core
{
    /// <summary>Where the launcher keeps its own files: %LOCALAPPDATA%\BlackMesaVR (prefs, release cache, sessions, log).</summary>
    public static class AppPaths
    {
        public static string DataRoot
        {
            get
            {
                var over = Environment.GetEnvironmentVariable("BMVR_LAUNCHER_DATA");   // tests
                var root = !string.IsNullOrEmpty(over) ? over
                    : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "BlackMesaVR");
                Directory.CreateDirectory(root);
                return root;
            }
        }
        public static string Sessions => Dir("sessions");
        public static string Reports => Dir("reports");
        public static string LogFile => Path.Combine(DataRoot, "launcher.log");
        public static string PrefsFile => Path.Combine(DataRoot, "launcher.json");
        public static string ReleaseCache => Path.Combine(DataRoot, "releases.json");

        public static string ExePath => Process.GetCurrentProcess().MainModule.FileName;
        public static string ExeDir => Path.GetDirectoryName(ExePath);
        public const string ExeName = "BMVR-Launcher.exe";

        public static string Release
        {
            get
            {
                var a = Assembly.GetExecutingAssembly().GetCustomAttribute<AssemblyInformationalVersionAttribute>();
                var v = a?.InformationalVersion ?? "dev build";
                // A dev build carries "dev build|commit|commit date|build time" (BMVR.Launcher.csproj, BmvrGitInfo).
                var p = v.Split('|');
                if (p.Length < 3) return v;
                var built = p.Length >= 4 && DateTime.TryParseExact(p[3], "yyyy-MM-dd HH:mm", System.Globalization.CultureInfo.InvariantCulture,
                    System.Globalization.DateTimeStyles.None, out var t) ? t : File.GetLastWriteTime(ExePath);
                return ModInstall.BuildLabel(p[1], built);
            }
        }

        private static string Dir(string name)
        {
            var d = Path.Combine(DataRoot, name);
            Directory.CreateDirectory(d);
            return d;
        }
    }

    /// <summary>launcher.log: one line per event, the newest 2 MB kept (rotated once to launcher.old.log).</summary>
    public static class Log
    {
        private static readonly object Gate = new object();

        public static void Info(string fmt, params object[] args) => Write("INFO", args.Length > 0 ? string.Format(fmt, args) : fmt);
        public static void Warn(string fmt, params object[] args) => Write("WARN", args.Length > 0 ? string.Format(fmt, args) : fmt);
        public static void Error(string msg, Exception e = null) => Write("ERROR", e == null ? msg : msg + ": " + e);

        private static void Write(string level, string msg)
        {
            try
            {
                lock (Gate)
                {
                    var path = AppPaths.LogFile;
                    if (File.Exists(path) && new FileInfo(path).Length > 2 * 1024 * 1024)
                    {
                        var old = Path.Combine(AppPaths.DataRoot, "launcher.old.log");
                        if (File.Exists(old)) File.Delete(old);
                        File.Move(path, old);
                    }
                    File.AppendAllText(path, DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss") + " " + level + " " + msg + Environment.NewLine, Encoding.UTF8);
                }
            }
            catch (Exception) { }
        }
    }

    /// <summary>The launcher's own settings (launcher.json). Unknown keys are kept.</summary>
    public sealed class Prefs
    {
        private readonly Dictionary<string, object> data;
        private Prefs(Dictionary<string, object> d) { data = d; }

        public static Prefs Load()
        {
            try
            {
                if (File.Exists(AppPaths.PrefsFile) && Json.Parse(File.ReadAllText(AppPaths.PrefsFile)) is Dictionary<string, object> d)
                    return new Prefs(d);
            }
            catch (Exception e) { Log.Warn("launcher.json unreadable, defaults used: " + e.Message); }
            return new Prefs(new Dictionary<string, object>(StringComparer.Ordinal));
        }

        public void Save()
        {
            try { FileUtil.WriteAtomic(AppPaths.PrefsFile, Json.Write(data)); }
            catch (Exception e) { Log.Warn("launcher.json not saved: " + e.Message); }
        }

        public string GameDir { get => Json.Str(data, "game_dir"); set => data["game_dir"] = value; }
        /// <summary>Check GitHub for a newer release when the launcher starts.</summary>
        public bool CheckOnStart { get => Json.Bool(data, "check_updates", true); set => data["check_updates"] = value; }
        /// <summary>Offer experimental betas too (pre-releases).</summary>
        public bool IncludeBetas { get => Json.Bool(data, "include_betas", false); set => data["include_betas"] = value; }
        /// <summary>A release the player said "skip" to: not offered again at start (still listed on the Updates page).</summary>
        public string SkippedRelease { get => Json.Str(data, "skipped_release"); set => data["skipped_release"] = value; }
        /// <summary>Play the game's menu sounds (read from the game's files) on hover and click.</summary>
        public bool MenuSounds { get => Json.Bool(data, "menu_sounds", true); set => data["menu_sounds"] = value; }
        public double MenuVolume { get => Math.Max(0, Math.Min(1, Json.Num(data, "menu_volume", 0.35))); set => data["menu_volume"] = value; }
        public bool CloseOnLaunch { get => Json.Bool(data, "close_on_launch", false); set => data["close_on_launch"] = value; }
        public string LastControllerFamily { get => Json.Str(data, "controller_family"); set => data["controller_family"] = value; }
        /// <summary>Game starts kept on PERFORMANCE (at most 10; the oldest goes first).</summary>
        public int KeepSessions => Math.Max(1, Math.Min(10, (int)Json.Num(data, "keep_sessions", 10)));
        /// <summary>When the last update check ran (UTC, ISO 8601).</summary>
        public string LastCheck { get => Json.Str(data, "last_check"); set => data["last_check"] = value; }
    }

    public static class FileUtil
    {
        public static void WriteAtomic(string path, string text) => WriteAtomic(path, new UTF8Encoding(false).GetBytes(text));

        public static void WriteAtomic(string path, byte[] bytes)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            var tmp = path + ".tmp";
            File.WriteAllBytes(tmp, bytes);
            if (File.Exists(path)) File.Replace(tmp, path, null);
            else File.Move(tmp, path);
        }

        public static string Sha256(string path)
        {
            using (var sha = SHA256.Create())
            using (var f = File.OpenRead(path))
                return Hex(sha.ComputeHash(f));
        }

        public static string Hex(byte[] b)
        {
            var sb = new StringBuilder(b.Length * 2);
            foreach (var x in b) sb.Append(x.ToString("x2"));
            return sb.ToString();
        }

        public static void DeleteDirectory(string dir)
        {
            if (!Directory.Exists(dir)) return;
            foreach (var f in Directory.GetFiles(dir, "*", SearchOption.AllDirectories))
                File.SetAttributes(f, FileAttributes.Normal);
            Directory.Delete(dir, true);
        }

        /// <summary>Text of a file another process may hold open for writing (the game's log).</summary>
        public static string ReadShared(string path, long maxBytes = 64L * 1024 * 1024)
        {
            using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
            {
                long len = Math.Min(fs.Length, maxBytes);
                if (fs.Length > maxBytes) fs.Seek(-len, SeekOrigin.End);
                var buf = new byte[len];
                int read = 0;
                while (read < len)
                {
                    int n = fs.Read(buf, read, (int)(len - read));
                    if (n <= 0) break;
                    read += n;
                }
                return Encoding.Default.GetString(buf, 0, read);
            }
        }

        public static string HumanSize(long bytes)
        {
            if (bytes >= 1024L * 1024 * 1024) return (bytes / 1024.0 / 1024 / 1024).ToString("0.0") + " GB";
            if (bytes >= 1024 * 1024) return (bytes / 1024.0 / 1024).ToString("0.0") + " MB";
            if (bytes >= 1024) return (bytes / 1024.0).ToString("0") + " KB";
            return bytes + " B";
        }

        public static void OpenInExplorer(string path)
        {
            try
            {
                if (File.Exists(path)) Process.Start("explorer.exe", "/select,\"" + path + "\"");
                else if (Directory.Exists(path)) Process.Start("explorer.exe", "\"" + path + "\"");
            }
            catch (Exception e) { Log.Warn("explorer: " + e.Message); }
        }

        public static void OpenUrl(string url)
        {
            try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); }
            catch (Exception e) { Log.Warn("open " + url + ": " + e.Message); }
        }
    }

    /// <summary>Giving memory back while the launcher waits in the background (the game and the VR runtime need it more).</summary>
    public static class Memory
    {
        [System.Runtime.InteropServices.DllImport("psapi.dll")]
        private static extern bool EmptyWorkingSet(IntPtr process);

        /// <summary>A full collection that also compacts the large-object heap (file reads, downloads), so the freed
        /// pages go back to Windows.</summary>
        public static void Collect()
        {
            System.Runtime.GCSettings.LargeObjectHeapCompactionMode = System.Runtime.GCLargeObjectHeapCompactionMode.CompactOnce;
            GC.Collect();
            GC.WaitForPendingFinalizers();
            GC.Collect();
        }

        /// <summary>Collect, then let Windows page out the rest of the launcher (as it does for a minimised window under
        /// pressure, only at once). Pages come back as they are touched when the window is shown again.</summary>
        public static void Trim()
        {
            try
            {
                Collect();
                using (var p = Process.GetCurrentProcess()) EmptyWorkingSet(p.Handle);
            }
            catch (Exception e) { Log.Warn("trim: " + e.Message); }
        }
    }
}
