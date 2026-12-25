using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;

namespace BMVR.Launcher.Core
{
    /// <summary>One 10 s window: a "frames" line of bmvr_session.jsonl (src/bmvr_sampler.cpp BudgetTick).</summary>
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

    /// <summary>
    /// What a game start was, from the mod's bmvr_session.jsonl (src/bmvr_session_log.h): build, headset, eye size, and
    /// performance over time. One JSON object per line with a "type"; the first line is {"type":"start","format":N}.
    /// Unknown types and fields are skipped (the mod adds them without a new format); a newer format than
    /// <see cref="Format"/> is not read at all, because a field may mean something else there.
    /// </summary>
    public sealed class SessionSummary
    {
        /// <summary>The bmvr_session.jsonl format this launcher reads (kFormat in src/bmvr_session_log.cpp).</summary>
        public const int Format = 1;

        public string Id;                // folder name yyyyMMdd-HHmmss
        public DateTime Start, End;
        public string Release, Commit, Game = "Black Mesa", Controller, HeadsetSystem, RenderScale, Runtime;
        public int EyeWidth, EyeHeight;
        public int Errors, OffsetOk, OffsetTotal;
        public bool Crashed;
        /// <summary>Written by a newer mod in a format this launcher does not read: no numbers, only that note.</summary>
        public bool NewerFormat;
        public List<string> Maps = new List<string>();
        public List<PerfWindow> Windows = new List<PerfWindow>();
        public long SourceSize;
        public DateTime SourceTime;

        public string EyeSize => EyeWidth > 0 ? EyeWidth + " × " + EyeHeight : null;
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

        // ---------------------------------------------------------------- parsing (bmvr_session.jsonl)

        private static readonly Dictionary<string, string> GameNames = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
        {
            ["bms"] = "Black Mesa", ["bshift"] = "Blue Shift", ["bmmilitary"] = "Black Mesa: Military",
            ["asheep"] = "Azure Sheep", ["asheep_reborn"] = "Azure Sheep: Reborn",
        };

        public static SessionSummary Parse(string jsonl)
        {
            var s = new SessionSummary();
            string map = null;
            int index = 0;
            foreach (var raw in jsonl.Split('\n'))
            {
                var line = raw.Trim();
                if (line.Length < 2 || line[0] != '{') continue;
                object o;
                try { o = Json.Parse(line); }
                catch (Exception) { continue; }   // the line the game is writing right now
                switch (Json.Str(o, "type"))
                {
                    case "start":
                        if ((int)Json.Num(o, "format") > Format) { s.NewerFormat = true; return s; }
                        s.Release = Json.Str(o, "release");
                        s.Commit = Json.Str(o, "commit");
                        var leaf = Json.Str(o, "game", "bms");
                        s.Game = GameNames.TryGetValue(leaf, out var name) ? name : leaf;
                        if (DateTime.TryParse(Json.Str(o, "time", ""), CultureInfo.InvariantCulture, DateTimeStyles.AssumeLocal, out var t)) s.Start = t;
                        var rs = Json.Num(o, "render_scale");
                        if (rs > 0) s.RenderScale = rs.ToString("0.00", CultureInfo.InvariantCulture);
                        break;
                    case "offsets":
                        s.OffsetOk += (int)Json.Num(o, "ok");
                        s.OffsetTotal += (int)Json.Num(o, "total");
                        break;
                    case "eye":
                        if (s.EyeWidth == 0) { s.EyeWidth = (int)Json.Num(o, "width"); s.EyeHeight = (int)Json.Num(o, "height"); }
                        break;
                    case "controller":
                        if (s.Controller == null) { s.Controller = Json.Str(o, "name"); s.HeadsetSystem = Json.Str(o, "system"); }
                        break;
                    case "level":
                        map = Json.Bool(o, "gameplay") ? Json.Str(o, "map") : null;
                        if (map != null && !s.Maps.Contains(map)) s.Maps.Add(map);
                        break;
                    case "frames":
                        s.Windows.Add(new PerfWindow
                        {
                            Index = index++, Map = map,
                            Frames = (int)Json.Num(o, "frames"), OnTimePct = Json.Num(o, "on_time_pct"), BudgetMs = Json.Num(o, "on_time_ms"),
                            Hz = (int)Json.Num(o, "hz"), HzKnown = Json.Bool(o, "hz_known"),
                            P50 = Json.Num(o, "p50"), P95 = Json.Num(o, "p95"), P99 = Json.Num(o, "p99"), Max = Json.Num(o, "max"),
                            HasBudget = true, Fps = Json.Num(o, "fps"), RenderWorkMs = Json.Num(o, "render_work_ms"),
                            RenderPct = Json.Num(o, "render_pct"), MainCpuMs = Json.Num(o, "main_cpu_ms"), PoseWaitMs = Json.Num(o, "pose_wait_ms"),
                        });
                        break;
                    case "error":
                        s.Errors++;
                        break;
                }
            }
            return s;
        }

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
                ["eye_width"] = (double)EyeWidth,
                ["eye_height"] = (double)EyeHeight,
                ["render_scale"] = RenderScale,
                ["runtime"] = Runtime,
                ["errors"] = (double)Errors,
                ["offset_ok"] = (double)OffsetOk,
                ["offset_total"] = (double)OffsetTotal,
                ["crashed"] = Crashed,
                ["newer_format"] = NewerFormat,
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
                EyeWidth = (int)Json.Num(o, "eye_width"),
                EyeHeight = (int)Json.Num(o, "eye_height"),
                RenderScale = Json.Str(o, "render_scale"),
                Runtime = Json.Str(o, "runtime"),
                Errors = (int)Json.Num(o, "errors"),
                OffsetOk = (int)Json.Num(o, "offset_ok"),
                OffsetTotal = (int)Json.Num(o, "offset_total"),
                Crashed = Json.Bool(o, "crashed"),
                NewerFormat = Json.Bool(o, "newer_format"),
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
    /// bmvr_session.jsonl, bmvr_log.txt and their neighbours are copied to %LOCALAPPDATA%\BlackMesaVR\sessions\&lt;yyyyMMdd-HHmmss&gt;
    /// with a summary.json. The mod replaces those files at every game start, so this is the only history there is.
    /// The numbers come from bmvr_session.jsonl only; bmvr_log.txt is kept for bug reports, never parsed.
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

        /// <summary>Archives the game's current bmvr_session.jsonl unless it was archived already; returns the new session or null.</summary>
        public static SessionSummary ArchiveIfNew(ModInstall mod, string runtime, int keep, DateTime? knownStart = null)
        {
            var record = mod.SessionPath;
            if (!File.Exists(record)) return null;   // a mod from before the session record, or the game never got that far
            var fi = new FileInfo(record);
            if (fi.Length < 20) return null;
            foreach (var s0 in LoadAll().Take(5))
                if (s0.SourceSize == fi.Length && Math.Abs((s0.SourceTime - fi.LastWriteTimeUtc).TotalSeconds) < 2) return null;

            string text;
            try { text = FileUtil.ReadShared(record); }
            catch (Exception e) { Log.Warn("reading bmvr_session.jsonl: " + e.Message); return null; }
            var s = SessionSummary.Parse(text);
            if (s.NewerFormat) Log.Warn("bmvr_session.jsonl is in a newer format than this launcher reads (" + SessionSummary.Format + "): archived without numbers");
            s.SourceSize = fi.Length;
            s.SourceTime = fi.LastWriteTimeUtc;
            s.End = fi.LastWriteTime;
            // The start line has the game's start time; without it, the launch time when the launcher started the game,
            // else the end minus the perf windows (10 s each, from the first stereo frame).
            if (s.Start == default(DateTime) || s.Start > s.End)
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
            File.WriteAllText(Path.Combine(dir, "bmvr_session.jsonl"), text);
            foreach (var side in new[] { "bmvr_log.txt" }.Concat(SideFiles))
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

        /// <summary>The newest 10 s window of a running game's bmvr_session.jsonl (live view), or null.</summary>
        public static PerfWindow LiveWindow(string recordPath, out string map)
        {
            map = null;
            if (!File.Exists(recordPath)) return null;
            string text;
            try { text = FileUtil.ReadShared(recordPath); }   // ~100 KB an hour: whole, for the start line's format
            catch (Exception) { return null; }
            var s = SessionSummary.Parse(text);
            map = s.Maps.LastOrDefault();
            return s.Windows.LastOrDefault();
        }
    }
}
