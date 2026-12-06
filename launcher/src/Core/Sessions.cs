using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;

namespace BMVR.Launcher.Core
{
    /// <summary>One 10 s window of the mod's always-on "Frame times" / "Frame budget" lines (src/bmvr_sampler.cpp BudgetTick).</summary>
    public sealed class PerfWindow
    {
        public int Index;          // 10 s windows since the first one
        public string Map;
        public int Frames, Hz;
        public bool HzKnown;
        public double OnTimePct, BudgetMs, P50, P95, P99, Max;
        public double Fps, RenderWorkMs, RenderPct, MainCpuMs, PoseWaitMs;
        public bool HasBudget;
    }

    /// <summary>What a bmvr_log.txt says about a session: build, headset, eye size, and performance over time.</summary>
    public sealed class SessionSummary
    {
        public string Id;                // folder name yyyyMMdd-HHmmss
        public DateTime Start, End;
        public string Release, Commit, Game = "Black Mesa", Controller, HeadsetSystem, EyeSize, RenderScale, Runtime;
        public int Errors, OffsetOk, OffsetTotal, Faults;
        public bool PerfLog, Crashed;
        public List<string> Maps = new List<string>();
        public List<PerfWindow> Windows = new List<PerfWindow>();
        public long SourceSize;
        public DateTime SourceTime;

        public TimeSpan Duration => End > Start ? End - Start : TimeSpan.Zero;
        public TimeSpan VrTime => TimeSpan.FromSeconds(Windows.Count * 10);
        public bool HasPerf => Windows.Count > 0;

        private IEnumerable<PerfWindow> Weighted => Windows.Where(w => w.Frames > 0);
        private double Avg(Func<PerfWindow, double> f)
        {
            double frames = Weighted.Sum(w => (double)w.Frames);
            return frames > 0 ? Weighted.Sum(w => f(w) * w.Frames) / frames : 0;
        }
        public double OnTimePct => Avg(w => w.OnTimePct);
        public double P50 => Avg(w => w.P50);
        public double P95 => Avg(w => w.P95);
        public double P99 => Avg(w => w.P99);
        public double Fps => Windows.Where(w => w.HasBudget).Select(w => w.Fps).DefaultIfEmpty(0).Average();
        public double RenderPct => Windows.Where(w => w.HasBudget).Select(w => w.RenderPct).DefaultIfEmpty(0).Average();
        public int Hz => Windows.Where(w => w.HzKnown).Select(w => w.Hz).DefaultIfEmpty(Windows.Select(w => w.Hz).DefaultIfEmpty(0).Max()).Max();
        public double WorstP99 => Windows.Select(w => w.P99).DefaultIfEmpty(0).Max();
        public int StutterWindows => Windows.Count(w => w.OnTimePct < 75);

        /// <summary>Per map (maps the player was in for at least 30 s), on-time share and p95, worst first.</summary>
        public List<(string map, double onTime, double p95, int windows)> ByMap()
        {
            return Windows.Where(w => !string.IsNullOrEmpty(w.Map)).GroupBy(w => w.Map)
                .Where(g => g.Count() >= 3)
                .Select(g =>
                {
                    double fr = g.Sum(w => (double)w.Frames);
                    return (g.Key, fr > 0 ? g.Sum(w => w.OnTimePct * w.Frames) / fr : 0, fr > 0 ? g.Sum(w => w.P95 * w.Frames) / fr : 0, g.Count());
                })
                .OrderBy(x => x.Item2).ToList();
        }

        // ---------------------------------------------------------------- parsing
        private static readonly Regex Header = new Regex(@"^Black Mesa VR (.+?) \(commit (\S+)");
        private static readonly Regex FrameTimes = new Regex(
            @"^Frame times \((\d+) s\): (\d+) frames, ([\d.]+) % <= ([\d.]+) ms \((\d+) Hz([^)]*)\), p50 ([\d.]+), p95 ([\d.]+), p99 ([\d.]+), max ([\d.]+) ms");
        private static readonly Regex Budget = new Regex(
            @"^Frame budget \((\d+) s\): (\d+) frames, ([\d.]+) ms/frame \(([\d.]+) fps\) \| render thread: work ([\d.\-]+) \(([\d.\-]+) %\), polling GPU ([\d.]+), idle ([\d.]+) \| main thread: CPU ([\d.]+), pose wait ([\d.]+)");
        private static readonly Regex Level = new Regex(@"^LevelInit map=(\S+) eligible=(\d)");
        private static readonly Regex Offsets = new Regex(@"^Offset checks \S+: (\d+)/(\d+) ok");
        private static readonly Regex Eye = new Regex(@"finalRT=(\d+x\d+)");
        private static readonly Regex ControllerRe = new Regex(@"^Button map: controller (\S+) \(system '([^']*)'\)");
        private static readonly Regex Scale = new Regex(@"^VR config .*? RenderScale=([\d.]+)");

        public static SessionSummary Parse(string text)
        {
            var s = new SessionSummary();
            string map = null;
            PerfWindow pendingBudget = null;
            int index = 0;
            foreach (var raw in text.Split('\n'))
            {
                var line = raw.TrimEnd('\r');
                if (line.Length == 0) continue;
                Match m;
                if (s.Release == null && (m = Header.Match(line)).Success) { s.Release = m.Groups[1].Value; s.Commit = m.Groups[2].Value; continue; }
                if (line.StartsWith("Frame budget", StringComparison.Ordinal) && (m = Budget.Match(line)).Success)
                {
                    pendingBudget = new PerfWindow
                    {
                        HasBudget = true,
                        Fps = D(m.Groups[4].Value),
                        RenderWorkMs = D(m.Groups[5].Value),
                        RenderPct = D(m.Groups[6].Value),
                        MainCpuMs = D(m.Groups[9].Value),
                        PoseWaitMs = D(m.Groups[10].Value),
                    };
                    continue;
                }
                if (line.StartsWith("Frame times", StringComparison.Ordinal) && (m = FrameTimes.Match(line)).Success)
                {
                    var w = pendingBudget ?? new PerfWindow();
                    pendingBudget = null;
                    w.Index = index++;
                    w.Map = map;
                    w.Frames = int.Parse(m.Groups[2].Value, CultureInfo.InvariantCulture);
                    w.OnTimePct = D(m.Groups[3].Value);
                    w.BudgetMs = D(m.Groups[4].Value);
                    w.Hz = int.Parse(m.Groups[5].Value, CultureInfo.InvariantCulture);
                    w.HzKnown = m.Groups[6].Value.Contains("headset") && !m.Groups[6].Value.Contains("not known");
                    w.P50 = D(m.Groups[7].Value);
                    w.P95 = D(m.Groups[8].Value);
                    w.P99 = D(m.Groups[9].Value);
                    w.Max = D(m.Groups[10].Value);
                    s.Windows.Add(w);
                    continue;
                }
                if ((m = Level.Match(line)).Success)
                {
                    map = m.Groups[2].Value == "1" ? m.Groups[1].Value : null;
                    if (map != null && !s.Maps.Contains(map)) s.Maps.Add(map);
                    continue;
                }
                if ((m = Offsets.Match(line)).Success) { s.OffsetOk += int.Parse(m.Groups[1].Value); s.OffsetTotal += int.Parse(m.Groups[2].Value); continue; }
                if (s.EyeSize == null && line.Contains("helper scene backend ready") && (m = Eye.Match(line)).Success) { s.EyeSize = m.Groups[1].Value.Replace("x", " × "); continue; }
                if (s.Controller == null && (m = ControllerRe.Match(line)).Success) { s.Controller = m.Groups[1].Value; s.HeadsetSystem = m.Groups[2].Value; continue; }
                if (s.RenderScale == null && (m = Scale.Match(line)).Success) { s.RenderScale = m.Groups[1].Value; continue; }
                if (line.StartsWith("Command line:", StringComparison.Ordinal) && line.IndexOf("bshift", StringComparison.OrdinalIgnoreCase) >= 0) s.Game = "Blue Shift";
                if (line.Contains("[ERROR]")) s.Errors++;
                if (line.StartsWith("Access violations since last report", StringComparison.Ordinal)) s.Faults++;
                if (line.StartsWith("prof ", StringComparison.Ordinal)) s.PerfLog = true;
            }
            return s;
        }

        private static double D(string v) => double.Parse(v, NumberStyles.Float, CultureInfo.InvariantCulture);

        // ---------------------------------------------------------------- storage
        public Dictionary<string, object> ToJson()
        {
            return new Dictionary<string, object>(StringComparer.Ordinal)
            {
                ["id"] = Id,
                ["start"] = Start.ToString("o"),
                ["end"] = End.ToString("o"),
                ["release"] = Release,
                ["commit"] = Commit,
                ["game"] = Game,
                ["controller"] = Controller,
                ["headset_system"] = HeadsetSystem,
                ["eye_size"] = EyeSize,
                ["render_scale"] = RenderScale,
                ["runtime"] = Runtime,
                ["errors"] = (double)Errors,
                ["faults"] = (double)Faults,
                ["offset_ok"] = (double)OffsetOk,
                ["offset_total"] = (double)OffsetTotal,
                ["perf_log"] = PerfLog,
                ["crashed"] = Crashed,
                ["maps"] = Maps.Cast<object>().ToList(),
                ["source_size"] = (double)SourceSize,
                ["source_time"] = SourceTime.ToString("o"),
                ["windows"] = Windows.Select(w => (object)new List<object>
                {
                    (double)w.Frames, w.OnTimePct, w.BudgetMs, (double)w.Hz, w.HzKnown, w.P50, w.P95, w.P99, w.Max,
                    w.HasBudget, w.Fps, w.RenderWorkMs, w.RenderPct, w.MainCpuMs, w.PoseWaitMs, w.Map,
                }).ToList(),
            };
        }

        public static SessionSummary FromJson(object o)
        {
            var s = new SessionSummary
            {
                Id = Json.Str(o, "id"),
                Release = Json.Str(o, "release"),
                Commit = Json.Str(o, "commit"),
                Game = Json.Str(o, "game", "Black Mesa"),
                Controller = Json.Str(o, "controller"),
                HeadsetSystem = Json.Str(o, "headset_system"),
                EyeSize = Json.Str(o, "eye_size"),
                RenderScale = Json.Str(o, "render_scale"),
                Runtime = Json.Str(o, "runtime"),
                Errors = (int)Json.Num(o, "errors"),
                Faults = (int)Json.Num(o, "faults"),
                OffsetOk = (int)Json.Num(o, "offset_ok"),
                OffsetTotal = (int)Json.Num(o, "offset_total"),
                PerfLog = Json.Bool(o, "perf_log"),
                Crashed = Json.Bool(o, "crashed"),
                SourceSize = (long)Json.Num(o, "source_size"),
            };
            DateTime.TryParse(Json.Str(o, "start", ""), CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind, out s.Start);
            DateTime.TryParse(Json.Str(o, "end", ""), CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind, out s.End);
            DateTime.TryParse(Json.Str(o, "source_time", ""), CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind, out s.SourceTime);
            foreach (var m in Json.Arr(o, "maps") ?? new List<object>()) if (m is string ms) s.Maps.Add(ms);
            int i = 0;
            foreach (var w in Json.Arr(o, "windows") ?? new List<object>())
            {
                if (!(w is List<object> a) || a.Count < 16) continue;
                double N(int k) => a[k] is double d ? d : 0;
                s.Windows.Add(new PerfWindow
                {
                    Index = i++, Frames = (int)N(0), OnTimePct = N(1), BudgetMs = N(2), Hz = (int)N(3), HzKnown = a[4] is bool b && b,
                    P50 = N(5), P95 = N(6), P99 = N(7), Max = N(8), HasBudget = a[9] is bool hb && hb, Fps = N(10),
                    RenderWorkMs = N(11), RenderPct = N(12), MainCpuMs = N(13), PoseWaitMs = N(14), Map = a[15] as string,
                });
            }
            return s;
        }
    }

    /// <summary>
    /// Past sessions: after each game session (the launcher's, or one started from Steam, found at the next launcher start)
    /// bmvr_log.txt and its neighbours are copied to %LOCALAPPDATA%\BlackMesaVR\sessions\&lt;yyyyMMdd-HHmmss&gt; with a
    /// summary.json. The mod replaces bmvr_log.txt at every game start, so this is the only history there is.
    /// </summary>
    public static class SessionStore
    {
        public static readonly string[] SideFiles =
        {
            "bmvr_log-before-restart.txt", "bmvr_crash.txt", "bmvr_fault.txt", "bmvr_heartbeat.txt", "bms_d3d9.log",
        };

        public static List<SessionSummary> LoadAll()
        {
            var list = new List<SessionSummary>();
            foreach (var dir in Directory.GetDirectories(AppPaths.Sessions).OrderByDescending(d => d, StringComparer.Ordinal))
            {
                var f = Path.Combine(dir, "summary.json");
                if (!File.Exists(f)) continue;
                try { list.Add(SessionSummary.FromJson(Json.Parse(File.ReadAllText(f)))); }
                catch (Exception e) { Log.Warn("session " + dir + ": " + e.Message); }
            }
            return list;
        }

        public static string FolderOf(SessionSummary s) => Path.Combine(AppPaths.Sessions, s.Id ?? "none");

        /// <summary>Archives the game's current bmvr_log.txt unless it was archived already; returns the new session or null.</summary>
        public static SessionSummary ArchiveIfNew(ModInstall mod, string runtime, int keep, DateTime? knownStart = null)
        {
            var log = mod.LogPath;
            if (!File.Exists(log)) return null;
            var fi = new FileInfo(log);
            if (fi.Length < 200) return null;
            foreach (var s0 in LoadAll().Take(5))
                if (s0.SourceSize == fi.Length && Math.Abs((s0.SourceTime - fi.LastWriteTimeUtc).TotalSeconds) < 2) return null;

            string text;
            try { text = FileUtil.ReadShared(log); }
            catch (Exception e) { Log.Warn("reading bmvr_log.txt: " + e.Message); return null; }
            var s = SessionSummary.Parse(text);
            s.SourceSize = fi.Length;
            s.SourceTime = fi.LastWriteTimeUtc;
            s.End = fi.LastWriteTime;
            // The mod truncates the same file at each start, so its creation time is old: the start is the launch time when the
            // launcher started the game, else the end minus the perf windows (10 s each, from the first stereo frame).
            s.Start = knownStart.HasValue && knownStart.Value < s.End && (s.End - knownStart.Value).TotalHours < 48
                ? knownStart.Value
                : s.End - TimeSpan.FromSeconds(Math.Max(s.Windows.Count * 10 + 30, 1));
            s.Runtime = runtime;
            var hb = Path.Combine(mod.GameDir, "bmvr_crash.txt");
            s.Crashed = File.Exists(hb) && File.GetLastWriteTime(hb) >= s.Start.AddMinutes(-1);

            s.Id = s.Start.ToString("yyyyMMdd-HHmmss");
            var dir = Path.Combine(AppPaths.Sessions, s.Id);
            for (int n = 2; Directory.Exists(dir); n++) dir = Path.Combine(AppPaths.Sessions, s.Id + "-" + n);
            s.Id = Path.GetFileName(dir);
            Directory.CreateDirectory(dir);
            File.WriteAllText(Path.Combine(dir, "bmvr_log.txt"), text);
            foreach (var side in SideFiles)
            {
                var p = Path.Combine(mod.GameDir, side);
                try
                {
                    if (File.Exists(p) && File.GetLastWriteTime(p) >= s.Start.AddMinutes(-2) && new FileInfo(p).Length < 32 * 1024 * 1024)
                        File.WriteAllText(Path.Combine(dir, side), FileUtil.ReadShared(p));
                }
                catch (Exception e) { Log.Warn("copy " + side + ": " + e.Message); }
            }
            try { if (File.Exists(mod.ConfigPath)) File.Copy(mod.ConfigPath, Path.Combine(dir, "config.txt"), true); } catch (Exception) { }
            FileUtil.WriteAtomic(Path.Combine(dir, "summary.json"), Json.Write(s.ToJson()));
            Log.Info($"Session archived: {s.Id} ({s.Release}, {s.Windows.Count} perf windows, on time {s.OnTimePct:0.0}%)");
            Prune(keep);
            return s;
        }

        public static void Delete(SessionSummary s)
        {
            try { FileUtil.DeleteDirectory(FolderOf(s)); } catch (Exception e) { Log.Warn("delete session: " + e.Message); }
        }

        public static void Prune(int keep)
        {
            foreach (var dir in Directory.GetDirectories(AppPaths.Sessions).OrderByDescending(d => d, StringComparer.Ordinal).Skip(Math.Max(1, keep)))
            {
                try { FileUtil.DeleteDirectory(dir); } catch (Exception) { }
            }
        }

        /// <summary>The newest "Frame times" window in a running game's log (live view), or null.</summary>
        public static PerfWindow LiveWindow(string logPath, out string map)
        {
            map = null;
            if (!File.Exists(logPath)) return null;
            string text;
            try { text = FileUtil.ReadShared(logPath, 256 * 1024); }
            catch (Exception) { return null; }
            var s = SessionSummary.Parse(text);
            map = s.Maps.LastOrDefault();
            return s.Windows.LastOrDefault();
        }
    }
}
