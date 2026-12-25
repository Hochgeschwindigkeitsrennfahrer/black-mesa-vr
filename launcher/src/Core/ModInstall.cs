using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;

namespace BMVR.Launcher.Core
{
    /// <summary>
    /// The mod as installed in a Black Mesa folder: its release (read from d3d9.dll itself, which holds the release name
    /// the release script built it with, e.g. "stable-26768221.6"), the three DLL copies (AGENTS.md rule 1) and the game
    /// process.
    /// </summary>
    public sealed class ModInstall
    {
        public static readonly string[] DllCopies =
        {
            "d3d9.dll",
            Path.Combine("bin", "d3d9.dll"),
            Path.Combine("bin", "thirdparty", "dxvk-windows-x86", "d3d9.dll"),
        };
        public const string DevBuild = "dev build";
        private static readonly Regex ReleaseName = new Regex(@"(?:stable|experimental-beta|beta)-[0-9][0-9A-Za-z.\-]*", RegexOptions.CultureInvariant);

        public string GameDir { get; }
        public ModInstall(string gameDir) { GameDir = gameDir; }

        public string VrDir => Path.Combine(GameDir, "VR");
        public string ConfigPath => Path.Combine(VrDir, "config.txt");
        public string LogPath => Path.Combine(GameDir, "bmvr_log.txt");
        /// <summary>The mod's session record for programs (src/bmvr_session_log.h), read by the PERFORMANCE page.</summary>
        public string SessionPath => Path.Combine(GameDir, "bmvr_session.jsonl");
        public bool DllPresent => File.Exists(Path.Combine(GameDir, DllCopies[0]));
        public bool HasVrFolder => Directory.Exists(Path.Combine(VrDir, "openxr_helper64"));
        public bool Installed => DllPresent && HasVrFolder;

        /// <summary>The release name in d3d9.dll next to bms.exe: "stable-…", "dev build", or null (not the mod's DLL / none).</summary>
        public string InstalledRelease()
        {
            var path = Path.Combine(GameDir, DllCopies[0]);
            if (!File.Exists(path)) return null;
            try { return ReleaseOfDll(path); }
            catch (Exception e) { Log.Warn("reading " + path + ": " + e.Message); return null; }
        }

        public static string ReleaseOfDll(string path) => DllInfo(path).Release;

        /// <summary>What to show for the installed mod: the release name; for a dev build its commit and compile time
        /// ("dev 5577039 · built 8 Dec 2026, 13:52"), the DLL's file time when it is older than the build id.</summary>
        public string InstalledLabel()
        {
            var path = Path.Combine(GameDir, DllCopies[0]);
            try
            {
                if (!File.Exists(path)) return null;
                var f = DllInfo(path);
                if (f.Release != DevBuild) return f.Release;
                return BuildLabel(f.Commit, f.Built ?? File.GetLastWriteTime(path));
            }
            catch (Exception e) { Log.Warn("reading " + path + ": " + e.Message); return null; }
        }

        /// <summary>"dev 5577039 · built 8 Dec 2026, 13:52" (local build time); "dev build · built ..." without a commit.</summary>
        public static string BuildLabel(string commit, DateTime built)
        {
            var when = " · built " + built.ToString("d MMM yyyy, HH:mm", System.Globalization.CultureInfo.InvariantCulture);
            return (!string.IsNullOrEmpty(commit) && commit != "unknown" ? "dev " + commit : "dev build") + when;
        }

        private sealed class DllFacts { public long Length; public DateTime Written; public string Release, Sha256, Commit, Date; public DateTime? Built; }
        private static readonly Dictionary<string, DllFacts> dllFacts = new Dictionary<string, DllFacts>(StringComparer.OrdinalIgnoreCase);

        /// <summary>Release name and SHA-256 of a DLL, read once per version of the file (same size and write time): the
        /// PLAY checks ask for all three copies on every visit, and each read is a 6.5 MB file.</summary>
        private static DllFacts DllInfo(string path)
        {
            var fi = new FileInfo(path);
            lock (dllFacts)
                if (dllFacts.TryGetValue(fi.FullName, out var known) && known.Length == fi.Length && known.Written == fi.LastWriteTimeUtc) return known;
            var bytes = File.ReadAllBytes(path);
            string sha;
            using (var h = System.Security.Cryptography.SHA256.Create()) sha = FileUtil.Hex(h.ComputeHash(bytes));
            var facts = new DllFacts { Length = bytes.Length, Written = fi.LastWriteTimeUtc, Release = ReleaseOf(bytes), Sha256 = sha };
            int id = Find(bytes, "BMVR-BUILD|", 0);   // release|commit|date|compile time, if a DLL ever carries it (none does yet)
            if (id >= 0)
            {
                int end = Array.IndexOf(bytes, (byte)0, id);
                var parts = Encoding.ASCII.GetString(bytes, id, (end < 0 ? Math.Min(bytes.Length, id + 200) : end) - id).Split('|');
                if (parts.Length >= 4) { facts.Commit = parts[2]; facts.Date = parts[3]; }
                // __DATE__ " " __TIME__: "Dec  8 2026 13:52:10"
                if (parts.Length >= 5 && DateTime.TryParseExact(System.Text.RegularExpressions.Regex.Replace(parts[4], " +", " "), "MMM d yyyy HH:mm:ss",
                        System.Globalization.CultureInfo.InvariantCulture, System.Globalization.DateTimeStyles.None, out var built)) facts.Built = built;
            }
            lock (dllFacts) dllFacts[fi.FullName] = facts;
            return facts;
        }

        /// <summary>The mod's DLL logs "Black Mesa VR %s (commit ...": without that format string it is not ours (stock DXVK).
        /// Then the first release name in the file, else "dev build". Searched in the bytes (no 13 MB string of the file).</summary>
        private static string ReleaseOf(byte[] b)
        {
            if (Find(b, "Black Mesa VR %s", 0) < 0) return null;
            int best = -1;
            string name = null;
            foreach (var prefix in new[] { "stable-", "experimental-beta-", "beta-" })
            {
                for (int at = Find(b, prefix, 0); at >= 0 && (best < 0 || at < best); at = Find(b, prefix, at + 1))
                {
                    var m = ReleaseName.Match(Encoding.ASCII.GetString(b, at, Math.Min(96, b.Length - at)));
                    if (m.Success && m.Index == 0) { best = at; name = m.Value.TrimEnd('.', '-'); break; }
                }
            }
            if (name != null) return name;
            return Find(b, DevBuild, 0) >= 0 ? DevBuild : null;
        }

        private static int Find(byte[] hay, string needle, int from)
        {
            var n = Encoding.ASCII.GetBytes(needle);
            for (int i = Array.IndexOf(hay, n[0], from); i >= 0 && i <= hay.Length - n.Length; i = Array.IndexOf(hay, n[0], i + 1))
            {
                int k = 1;
                while (k < n.Length && hay[i + k] == n[k]) k++;
                if (k == n.Length) return i;
            }
            return -1;
        }

        public sealed class CopyState
        {
            public string RelPath;
            public bool Exists;
            public string Sha256;
            public string Release;
        }

        public List<CopyState> Copies()
        {
            var list = new List<CopyState>();
            foreach (var rel in DllCopies)
            {
                var p = Path.Combine(GameDir, rel);
                var c = new CopyState { RelPath = rel, Exists = File.Exists(p) };
                if (c.Exists)
                {
                    try { var f = DllInfo(p); c.Sha256 = f.Sha256; c.Release = f.Release; }
                    catch (Exception e) { Log.Warn("hash " + p + ": " + e.Message); }
                }
                list.Add(c);
            }
            return list;
        }

        /// <summary>All three copies exist and are the same file.</summary>
        public static bool CopiesMatch(List<CopyState> c) => c.All(x => x.Exists && x.Sha256 != null) && c.Select(x => x.Sha256).Distinct().Count() == 1;

        /// <summary>Copies the DLL next to bms.exe over the other two (write new, then rename: never into a loaded DLL).</summary>
        public void RepairCopies()
        {
            if (GameProcess.Running(GameDir).Count > 0) throw new InvalidOperationException("Close Black Mesa first.");
            var src = Path.Combine(GameDir, DllCopies[0]);
            if (ReleaseOfDll(src) == null) throw new InvalidOperationException("d3d9.dll next to bms.exe is not the Black Mesa VR DLL.");
            foreach (var rel in DllCopies.Skip(1))
            {
                var dst = Path.Combine(GameDir, rel);
                Directory.CreateDirectory(Path.GetDirectoryName(dst));
                var tmp = dst + ".bmvr-new";
                File.Copy(src, tmp, true);
                if (File.Exists(dst)) File.Replace(tmp, dst, null); else File.Move(tmp, dst);
                Log.Info("Repaired " + rel + " from d3d9.dll");
            }
        }
    }

    /// <summary>Black Mesa processes (bms.exe), found by image path so a second install elsewhere is still seen.</summary>
    public static class GameProcess
    {
        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        private static extern bool QueryFullProcessImageName(IntPtr h, int flags, StringBuilder name, ref int size);
        [DllImport("kernel32.dll")]
        private static extern bool CloseHandle(IntPtr h);
        private const uint QueryLimited = 0x1000;

        public static string ImagePath(Process p)
        {
            var h = OpenProcess(QueryLimited, false, p.Id);
            if (h == IntPtr.Zero) return null;
            try
            {
                var sb = new StringBuilder(1024);
                int n = sb.Capacity;
                return QueryFullProcessImageName(h, 0, sb, ref n) ? sb.ToString() : null;
            }
            finally { CloseHandle(h); }
        }

        /// <summary>Every bms.exe; with <paramref name="gameDir"/> only those of that folder (all of them when a path cannot be read).</summary>
        public static List<Process> Running(string gameDir = null)
        {
            var list = new List<Process>();
            foreach (var p in Process.GetProcessesByName("bms"))
            {
                if (gameDir == null) { list.Add(p); continue; }
                var img = ImagePath(p);
                if (img == null || string.Equals(Path.GetDirectoryName(img), Path.GetFullPath(gameDir).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase))
                    list.Add(p);
            }
            return list;
        }

        public static bool AnyRunning => Process.GetProcessesByName("bms").Length > 0;
    }
}
