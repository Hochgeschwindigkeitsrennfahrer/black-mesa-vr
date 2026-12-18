using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Management;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace BMVR.Launcher.Core
{
    /// <summary>
    /// Takes personal identifiers out of report text: the user profile path (any X:\Users\name), the Windows user and
    /// computer names as whole words, Steam account folders (userdata\123) and SteamID64s. Versions, addresses and hashes stay.
    /// </summary>
    public sealed class Redactor
    {
        private readonly List<KeyValuePair<Regex, string>> rules = new List<KeyValuePair<Regex, string>>();

        public Redactor(IEnumerable<string> steamAccountIds)
        {
            const RegexOptions o = RegexOptions.IgnoreCase | RegexOptions.CultureInvariant;
            var profile = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            if (!string.IsNullOrEmpty(profile))
                rules.Add(Rule(Regex.Escape(profile).Replace(@"\\", @"(?:\\\\|\\|/)"), "%USERPROFILE%", o));
            rules.Add(Rule(@"(?<![A-Za-z])[A-Za-z]:(?:\\\\|\\|/)Users(?:\\\\|\\|/)(?!Public\b|Default\b|All Users\b)[^\\/\r\n""'<>|:*?]+", "%USERPROFILE%", o));
            var machine = Environment.MachineName;
            if (machine != null && machine.Length >= 3) rules.Add(Rule(@"(?<![\w-])" + Regex.Escape(machine) + @"(?![\w-])", "<computer>", o));
            var user = Environment.UserName;
            if (user != null && user.Length >= 3) rules.Add(Rule(@"(?<![\w])" + Regex.Escape(user) + @"(?![\w])", "<user>", o));
            rules.Add(Rule(@"(?<![0-9A-Za-z])7656119\d{10}(?![0-9A-Za-z])", "<steamid64>", o));
            rules.Add(Rule(@"(userdata(?:\\\\|\\|/))\d+", "$1<steamid>", o));
            foreach (var id in steamAccountIds ?? Enumerable.Empty<string>())
                if (id != null && id.Length >= 5 && id.All(char.IsDigit))
                    rules.Add(Rule(@"(?<![0-9A-Za-z])" + id + @"(?![0-9A-Za-z])", "<steamid>", o));
        }

        private static KeyValuePair<Regex, string> Rule(string pattern, string with, RegexOptions o) =>
            new KeyValuePair<Regex, string>(new Regex(pattern, o), with);

        public string Apply(string text)
        {
            foreach (var r in rules) text = r.Key.Replace(text, r.Value);
            return text;
        }
    }

    /// <summary>One file a report can hold, with a checkbox on the SUPPORT page.</summary>
    public sealed class ReportItem
    {
        public string Title, Detail, ZipName, SourcePath;
        public Func<string> Generate;      // generated text instead of a file
        public bool Include = true, Binary;
        public long Size;
    }

    /// <summary>The bug report zip: logs, config and a system summary, redacted, for a GitHub issue or Discord.</summary>
    public static class ReportBuilder
    {
        public static List<ReportItem> Collect(ModInstall mod, List<SessionSummary> sessions)
        {
            var items = new List<ReportItem>();
            // Side files from an earlier game start (the game only rewrites them when it needs them) start unticked.
            DateTime latest = mod != null && File.Exists(mod.LogPath) ? File.GetLastWriteTime(mod.LogPath) : DateTime.MinValue;
            DateTime sessionStart = latest == DateTime.MinValue ? DateTime.MinValue
                : sessions != null && sessions.Count > 0 && sessions[0].End >= latest.AddMinutes(-1) ? sessions[0].Start : latest.AddHours(-3);
            void AddFile(string title, string path, string zipName, string detail = null, bool include = true, bool binary = false, bool sideFile = false)
            {
                if (path == null || !File.Exists(path)) return;
                var fi = new FileInfo(path);
                if (sideFile && latest > DateTime.MinValue && fi.LastWriteTime.AddMinutes(2) < sessionStart)
                {
                    include = false;
                    detail = fi.LastWriteTime.ToString("g") + " · " + FileUtil.HumanSize(fi.Length) + " · from an earlier game start";
                }
                items.Add(new ReportItem
                {
                    Title = title, SourcePath = path, ZipName = zipName, Size = fi.Length, Include = include, Binary = binary,
                    Detail = detail ?? (fi.LastWriteTime.ToString("g") + " · " + FileUtil.HumanSize(fi.Length)),
                });
            }
            items.Add(new ReportItem { Title = "System summary", Detail = "Windows, CPU, GPU and driver, headset runtime, game build, mod files", ZipName = "system.txt", Generate = () => SystemSummary(mod) });
            if (mod != null)
            {
                AddFile("Mod log (latest game start)", mod.LogPath, "bmvr_log.txt");
                AddFile("Session record (latest game start)", mod.SessionPath, "bmvr_session.jsonl");
                AddFile("Mod log before the addon restart", Path.Combine(mod.GameDir, "bmvr_log-before-restart.txt"), "bmvr_log-before-restart.txt", sideFile: true);
                AddFile("Crash notes", Path.Combine(mod.GameDir, "bmvr_crash.txt"), "bmvr_crash.txt", sideFile: true);
                AddFile("Fault notes", Path.Combine(mod.GameDir, "bmvr_fault.txt"), "bmvr_fault.txt", sideFile: true);
                AddFile("Last heartbeat", Path.Combine(mod.GameDir, "bmvr_heartbeat.txt"), "bmvr_heartbeat.txt", sideFile: true);
                AddFile("DXVK log", Path.Combine(mod.GameDir, "bms_d3d9.log"), "bms_d3d9.log", sideFile: true);
                AddFile("Your VR settings (config.txt)", mod.ConfigPath, "config.txt");
                AddFile("Your console overrides (bmvr_local.cfg)", Path.Combine(mod.GameDir, "bms", "cfg", "bmvr_local.cfg"), "bmvr_local.cfg");
                var dump = Directory.Exists(mod.GameDir) ? Directory.GetFiles(mod.GameDir, "bmvr_crash-*.dmp").OrderByDescending(File.GetLastWriteTime).FirstOrDefault() : null;
                if (dump != null && new FileInfo(dump).Length < 64L * 1024 * 1024)
                    AddFile("Newest crash dump", dump, Path.GetFileName(dump),
                        "Helps with crashes. Holds a copy of game memory, so it is off by default.", include: false, binary: true);
            }
            if (sessions != null && sessions.Count > 0)
            {
                var recent = sessions.Take(5).ToList();
                items.Add(new ReportItem
                {
                    Title = "Performance of the last sessions", ZipName = "sessions.txt",
                    Detail = recent.Count + " session" + (recent.Count == 1 ? "" : "s") + ": frame times, on-time share, maps",
                    Generate = () => SessionsText(recent),
                });
                var prev = sessions.Skip(1).FirstOrDefault();
                if (prev != null)
                    AddFile("Mod log of the session before (" + prev.Start.ToString("g") + ")", Path.Combine(SessionStore.FolderOf(prev), "bmvr_log.txt"), "previous-session/bmvr_log.txt", include: false);
            }
            AddFile("Launcher log", AppPaths.LogFile, "launcher.log");
            return items;
        }

        public static string Build(List<ReportItem> items, string zipPath)
        {
            var steamIds = Steam.UserLaunchOptions().Select(l => l.AccountId).ToList();
            var red = new Redactor(steamIds);
            Directory.CreateDirectory(Path.GetDirectoryName(zipPath));
            var tmp = zipPath + ".tmp";
            // Everything in one folder named like the zip, so extracting it never spills files next to others.
            var root = Path.GetFileNameWithoutExtension(zipPath) + "/";
            using (var fs = new FileStream(tmp, FileMode.Create))
            using (var zip = new ZipArchive(fs, ZipArchiveMode.Create))
            {
                var readme = new StringBuilder();
                readme.AppendLine("Black Mesa VR bug report, " + DateTime.Now.ToString("yyyy-MM-dd HH:mm") + ", launcher " + AppPaths.Release);
                readme.AppendLine("Personal names and IDs were replaced by <user>, <computer>, <steamid> and %USERPROFILE%.");
                readme.AppendLine();
                foreach (var it in items.Where(i => i.Include))
                {
                    try
                    {
                        var entry = zip.CreateEntry(root + it.ZipName, CompressionLevel.Optimal);
                        using (var es = entry.Open())
                        {
                            if (it.Binary)
                            {
                                using (var src = new FileStream(it.SourcePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) src.CopyTo(es);
                            }
                            else
                            {
                                var text = it.Generate != null ? it.Generate() : FileUtil.ReadShared(it.SourcePath, 48L * 1024 * 1024);
                                var b = new UTF8Encoding(false).GetBytes(red.Apply(text));
                                es.Write(b, 0, b.Length);
                            }
                        }
                        readme.AppendLine("  " + it.ZipName + "  (" + it.Title + ")");
                    }
                    catch (Exception e)
                    {
                        readme.AppendLine("  " + it.ZipName + "  NOT INCLUDED: " + e.Message);
                        Log.Warn("report: " + it.ZipName + ": " + e.Message);
                    }
                }
                var r = zip.CreateEntry(root + "README.txt");
                using (var w = new StreamWriter(r.Open(), new UTF8Encoding(false))) w.Write(red.Apply(readme.ToString()));
            }
            if (File.Exists(zipPath)) File.Delete(zipPath);
            File.Move(tmp, zipPath);
            Log.Info("Report written: " + zipPath);
            return zipPath;
        }

        public static string SessionsText(List<SessionSummary> sessions)
        {
            var sb = new StringBuilder();
            foreach (var s in sessions)
            {
                sb.AppendLine($"== {s.Start:yyyy-MM-dd HH:mm} – {s.End:HH:mm}  {s.Game}  {s.Release} ({s.Commit})");
                sb.AppendLine($"   controller {s.Controller} / system '{s.HeadsetSystem}', runtime {s.Runtime}, eye {s.EyeSize}, RenderScale {s.RenderScale}");
                sb.AppendLine($"   offsets {s.OffsetOk}/{s.OffsetTotal}, errors {s.Errors}{(s.Crashed ? ", CRASH NOTE WRITTEN" : "")}{(s.NewerFormat ? ", session record in a newer format" : "")}");
                if (s.HasPerf)
                {
                    sb.AppendLine($"   VR time {s.VrTime:h\\:mm\\:ss}, {s.Hz} Hz, on time {s.OnTimePct:0.0} %, p50 {s.P50:0.00} ms, p95 {s.P95:0.00} ms, p99 {s.P99:0.00} ms, worst p99 {s.WorstP99:0.0} ms, {s.StutterWindows} windows under 75 % on time");
                    foreach (var m in s.ByMap()) sb.AppendLine($"     {m.map,-18} on time {m.onTime,5:0.0} %  p95 {m.p95,6:0.00} ms  ({m.windows * 10} s)");
                }
                sb.AppendLine();
            }
            return sb.ToString();
        }

        public static string SystemSummary(ModInstall mod)
        {
            var sb = new StringBuilder();
            void Line(string k, string v) => sb.AppendLine(k.PadRight(46) + " " + (v ?? "?"));
            Line("Launcher", AppPaths.Release);
            Line("Windows", OsName());
            Line("CPU", Wmi("Win32_Processor", "Name").FirstOrDefault());
            try
            {
                var mem = Wmi("Win32_ComputerSystem", "TotalPhysicalMemory").FirstOrDefault();
                if (mem != null) Line("RAM", (double.Parse(mem, CultureInfo.InvariantCulture) / 1024 / 1024 / 1024).ToString("0.0") + " GB");
            }
            catch (Exception) { }
            foreach (var gpu in WmiRows("Win32_VideoController", "Name", "DriverVersion", "AdapterRAM"))
                Line("GPU", gpu[0] + ", driver " + gpu[1]);
            var rt = OpenXr.Active();
            Line("OpenXR runtime", rt == null ? "none set" : rt.Name + " (" + rt.ManifestPath + (rt.ManifestExists ? "" : ", FILE MISSING") + ")");
            Line("Steam running", Steam.IsRunning ? "yes" : "no");
            if (mod != null)
            {
                Line("Game folder", mod.GameDir);
                Line("Game build (Steam)", Steam.GameBuild(mod.GameDir));
                Line("Mod release", mod.InstalledRelease());
                foreach (var c in mod.Copies())
                    Line("  " + c.RelPath, c.Exists ? (c.Release ?? "not the mod's DLL") + " sha256 " + (c.Sha256 ?? "?").Substring(0, Math.Min(16, (c.Sha256 ?? "?").Length)) : "MISSING");
                Line("OpenXR helper", File.Exists(Path.Combine(mod.VrDir, "openxr_helper64", "OpenXRHelper64.exe")) ? "present" : "MISSING");
                Line("Black Mesa running", GameProcess.Running(mod.GameDir).Count > 0 ? "yes" : "no");
            }
            var users = Steam.UserLaunchOptions();   // newest localconfig.vdf first: the account last used on this PC
            if (users.Count > 0)
                Line("Launch options", "\"" + users[0].Options.Trim() + "\"" + (users.Count > 1 ? " (newest of " + users.Count + " Steam accounts on this PC)" : ""));
            return sb.ToString();
        }

        public static string OsName()
        {
            try
            {
                using (var k = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\Microsoft\Windows NT\CurrentVersion"))
                {
                    var name = k?.GetValue("ProductName") as string;
                    var build = k?.GetValue("CurrentBuild") as string;
                    var disp = k?.GetValue("DisplayVersion") as string;
                    if (int.TryParse(build, out var b) && b >= 22000 && name != null) name = name.Replace("Windows 10", "Windows 11");
                    return name + " " + disp + " (build " + build + ")";
                }
            }
            catch (Exception) { return Environment.OSVersion.ToString(); }
        }

        private static IEnumerable<string> Wmi(string cls, string prop) => WmiRows(cls, prop).Select(r => r[0]);

        private static List<string[]> WmiRows(string cls, params string[] props)
        {
            var list = new List<string[]>();
            try
            {
                using (var s = new ManagementObjectSearcher("SELECT " + string.Join(",", props) + " FROM " + cls))
                    foreach (ManagementObject mo in s.Get())
                        list.Add(props.Select(p => Convert.ToString(mo[p], CultureInfo.InvariantCulture)).ToArray());
            }
            catch (Exception e) { Log.Warn("WMI " + cls + ": " + e.Message); }
            return list;
        }
    }
}
