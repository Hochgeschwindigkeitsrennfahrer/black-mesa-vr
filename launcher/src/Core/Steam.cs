using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using Microsoft.Win32;

namespace BMVR.Launcher.Core
{
    /// <summary>Valve KeyValues text (libraryfolders.vdf, appmanifest_*.acf, localconfig.vdf). Keys are case-insensitive.</summary>
    public sealed class Vdf
    {
        public readonly Dictionary<string, object> Root = new Dictionary<string, object>(StringComparer.OrdinalIgnoreCase);

        public static Vdf Parse(string text)
        {
            var v = new Vdf();
            int i = 0;
            Block(text, ref i, v.Root);
            return v;
        }

        public static Vdf Load(string path) => Parse(File.ReadAllText(path, Encoding.UTF8));

        /// <summary>Value at a path of keys, e.g. ("UserLocalConfigStore", "Software", "Valve", "Steam", "apps", "362890", "LaunchOptions").</summary>
        public object Get(params string[] path)
        {
            object cur = Root;
            foreach (var k in path)
            {
                if (!(cur is Dictionary<string, object> d) || !d.TryGetValue(k, out cur)) return null;
            }
            return cur;
        }

        private static void Block(string s, ref int i, Dictionary<string, object> into)
        {
            while (true)
            {
                var key = Token(s, ref i);
                if (key == null || key == "}") return;
                var next = Token(s, ref i);
                if (next == null) return;
                if (next == "{")
                {
                    var child = new Dictionary<string, object>(StringComparer.OrdinalIgnoreCase);
                    Block(s, ref i, child);
                    into[key] = child;
                }
                else into[key] = next;
            }
        }

        private static string Token(string s, ref int i)
        {
            while (i < s.Length)
            {
                char c = s[i];
                if (char.IsWhiteSpace(c)) { i++; continue; }
                if (c == '/' && i + 1 < s.Length && s[i + 1] == '/') { while (i < s.Length && s[i] != '\n') i++; continue; }
                if (c == '{' || c == '}') { i++; return c.ToString(); }
                if (c == '"')
                {
                    var sb = new StringBuilder();
                    i++;
                    while (i < s.Length && s[i] != '"')
                    {
                        if (s[i] == '\\' && i + 1 < s.Length) { i++; sb.Append(s[i] == 'n' ? '\n' : s[i] == 't' ? '\t' : s[i]); }
                        else sb.Append(s[i]);
                        i++;
                    }
                    i++;
                    return sb.ToString();
                }
                int start = i;
                while (i < s.Length && !char.IsWhiteSpace(s[i]) && s[i] != '{' && s[i] != '}' && s[i] != '"') i++;
                return s.Substring(start, i - start);
            }
            return null;
        }
    }

    /// <summary>Steam facts the launcher needs: where Black Mesa is, its build, the player's launch options.</summary>
    public static class Steam
    {
        public const string AppId = "362890";

        public static string SteamDir
        {
            get
            {
                foreach (var (hive, key, value) in new[]
                {
                    (Registry.CurrentUser, @"Software\Valve\Steam", "SteamPath"),
                    (Registry.LocalMachine, @"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath"),
                    (Registry.LocalMachine, @"SOFTWARE\Valve\Steam", "InstallPath"),
                })
                {
                    try
                    {
                        using (var k = hive.OpenSubKey(key))
                        {
                            var p = k?.GetValue(value) as string;
                            if (!string.IsNullOrEmpty(p) && Directory.Exists(p)) return Path.GetFullPath(p.Replace('/', '\\'));
                        }
                    }
                    catch (Exception) { }
                }
                return null;
            }
        }

        public static IEnumerable<string> Libraries()
        {
            var steam = SteamDir;
            if (steam == null) yield break;
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { steam };
            yield return steam;
            var vdf = Path.Combine(steam, "steamapps", "libraryfolders.vdf");
            Vdf lib = null;
            try { if (File.Exists(vdf)) lib = Vdf.Load(vdf); } catch (Exception e) { Log.Warn("libraryfolders.vdf: " + e.Message); }
            if (!(lib?.Get("libraryfolders") is Dictionary<string, object> folders)) yield break;
            foreach (var entry in folders.Values)
            {
                var path = entry is Dictionary<string, object> d && d.TryGetValue("path", out var p) ? p as string : entry as string;
                if (string.IsNullOrEmpty(path)) continue;
                path = path.Replace("\\\\", "\\");
                if (Directory.Exists(path) && seen.Add(path)) yield return path;
            }
        }

        /// <summary>The Black Mesa folder (holds bms.exe): next to the launcher, the remembered one, then Steam's libraries.</summary>
        public static string FindGame(string remembered)
        {
            foreach (var dir in new[] { AppPaths.ExeDir, remembered })
                if (IsGameDir(dir)) return dir;
            foreach (var lib in Libraries())
            {
                var acf = Path.Combine(lib, "steamapps", "appmanifest_" + AppId + ".acf");
                string installdir = "Black Mesa";
                try { if (File.Exists(acf)) installdir = (Vdf.Load(acf).Get("AppState", "installdir") as string) ?? installdir; } catch (Exception) { }
                var dir = Path.Combine(lib, "steamapps", "common", installdir);
                if (IsGameDir(dir)) return dir;
            }
            return null;
        }

        public static bool IsGameDir(string dir) => !string.IsNullOrEmpty(dir) && File.Exists(Path.Combine(dir, "bms.exe"));

        /// <summary>Steam's build id of the installed game (appmanifest), or null.</summary>
        public static string GameBuild(string gameDir)
        {
            try
            {
                var lib = Path.GetFullPath(Path.Combine(gameDir, "..", "..", ".."));
                var acf = Path.Combine(lib, "steamapps", "appmanifest_" + AppId + ".acf");
                return File.Exists(acf) ? Vdf.Load(acf).Get("AppState", "buildid") as string : null;
            }
            catch (Exception) { return null; }
        }

        public sealed class LaunchOptions
        {
            public string AccountId;   // userdata folder name (redacted in reports)
            public string Options;
            public DateTime Modified;
        }

        /// <summary>The Black Mesa launch options of each Steam user on this PC, newest localconfig first.</summary>
        public static List<LaunchOptions> UserLaunchOptions()
        {
            var list = new List<LaunchOptions>();
            var steam = SteamDir;
            if (steam == null) return list;
            var userdata = Path.Combine(steam, "userdata");
            if (!Directory.Exists(userdata)) return list;
            foreach (var u in Directory.GetDirectories(userdata))
            {
                var cfg = Path.Combine(u, "config", "localconfig.vdf");
                if (!File.Exists(cfg)) continue;
                try
                {
                    var v = Vdf.Load(cfg);
                    var apps = v.Get("UserLocalConfigStore", "Software", "Valve", "Steam", "apps") as Dictionary<string, object>
                        ?? v.Get("UserLocalConfigStore", "Software", "Valve", "Steam", "Apps") as Dictionary<string, object>;
                    string opts = null;
                    if (apps != null && apps.TryGetValue(AppId, out var app) && app is Dictionary<string, object> a && a.TryGetValue("LaunchOptions", out var o))
                        opts = o as string;
                    list.Add(new LaunchOptions { AccountId = Path.GetFileName(u), Options = opts ?? "", Modified = File.GetLastWriteTime(cfg) });
                }
                catch (Exception e) { Log.Warn("localconfig.vdf " + cfg + ": " + e.Message); }
            }
            return list.OrderByDescending(l => l.Modified).ToList();
        }

        public static bool IsRunning => Process.GetProcessesByName("steam").Length > 0;

        public static void LaunchGame()
        {
            Log.Info("Launching Black Mesa through Steam (steam://rungameid/" + AppId + ")");
            Process.Start(new ProcessStartInfo("steam://rungameid/" + AppId) { UseShellExecute = true });
        }

        public static bool HasBlueShift(string gameDir) => BlueShiftDir(gameDir) != null;

        /// <summary>
        /// The Blue Shift folder the game's addon list starts: the Workshop item's bshift folder
        /// (steamapps\workshop\content\362890\&lt;id&gt;\bshift in Black Mesa's library), which the engine is given as a full
        /// -game path. A bshift folder next to bms.exe (an old manual copy, never updated by Steam) only when there is
        /// no Workshop copy. Null when neither has a Blue Shift gameinfo.txt.
        /// </summary>
        public static string BlueShiftDir(string gameDir)
        {
            if (gameDir == null) return null;
            try
            {
                var workshop = Path.GetFullPath(Path.Combine(gameDir, "..", "..", "workshop", "content", AppId.ToString()));
                if (Directory.Exists(workshop))
                    foreach (var item in Directory.GetDirectories(workshop))
                    {
                        var gi = Path.Combine(item, "bshift", "gameinfo.txt");
                        if (File.Exists(gi) && File.ReadAllText(gi).IndexOf("Blue Shift", StringComparison.OrdinalIgnoreCase) >= 0)
                            return Path.Combine(item, "bshift");
                    }
            }
            catch (Exception e) { Log.Warn("workshop: " + e.Message); }
            var local = Path.Combine(gameDir, "bshift");
            return File.Exists(Path.Combine(local, "gameinfo.txt")) ? local : null;
        }

        /// <summary>The -game value for a Blue Shift folder: "bshift" for the one next to bms.exe, else its full path. The
        /// path goes through Steam's -applaunch, so it is the 8.3 short form when Windows has one (no spaces to quote),
        /// else quoted.</summary>
        private static string GameArg(string gameDir, string bsDir)
        {
            if (string.Equals(Path.GetFullPath(bsDir), Path.GetFullPath(Path.Combine(gameDir, "bshift")), StringComparison.OrdinalIgnoreCase)) return "bshift";
            var sb = new System.Text.StringBuilder(520);
            if (GetShortPathName(bsDir, sb, sb.Capacity) > 0 && sb.ToString().IndexOf(' ') < 0) return sb.ToString();
            return "\"" + bsDir + "\"";
        }

        [System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
        private static extern int GetShortPathName(string longPath, System.Text.StringBuilder shortPath, int size);

        /// <summary>
        /// Starts Blue Shift through Steam: steam.exe -applaunch 362890 -game bshift. Steam adds the player's own launch
        /// options and starts the game as it always does. Not a steam://run URL (Steam asks to confirm URL arguments),
        /// and not bms.exe directly: Steam runs games with Windows' "no error dialogs" mode, and the game counts on it.
        /// launcher.dll loads bin\sourcevr.dll on every start, which cannot load next to the game's newer
        /// openvr_api.dll (no VR_Init / VR_Shutdown); under Steam that fails quietly, started directly it stops the
        /// start with two "Entry Point Not Found" boxes.
        /// </summary>
        public static void LaunchBlueShift(string gameDir)
        {
            var bs = BlueShiftDir(gameDir) ?? throw new InvalidOperationException("Blue Shift was not found: subscribe to it on the Steam Workshop.");
            var game = GameArg(gameDir, bs);
            var steam = SteamDir == null ? null : Path.Combine(SteamDir, "steam.exe");
            if (steam != null && File.Exists(steam))
            {
                Log.Info("Launching Blue Shift through Steam: steam.exe -applaunch " + AppId + " -game " + game + " (" + bs + ")");
                Process.Start(new ProcessStartInfo(steam, "-applaunch " + AppId + " -game " + game) { UseShellExecute = false }).Dispose();
                return;
            }
            // No steam.exe found: start bms.exe as Steam would, with its error mode (inherited by the new process).
            var opts = UserLaunchOptions().OrderByDescending(o => o.Modified).FirstOrDefault()?.Options ?? "";
            var args = ("-steam -game " + game + " " + opts).Trim();
            Log.Info("Launching Blue Shift: bms.exe " + args + " (steam.exe not found)");
            var psi = new ProcessStartInfo(Path.Combine(gameDir, "bms.exe"), args) { UseShellExecute = false, WorkingDirectory = gameDir };
            psi.EnvironmentVariables["SteamAppId"] = AppId.ToString();
            psi.EnvironmentVariables["SteamGameId"] = AppId.ToString();
            uint old = SetErrorMode(SemFailCriticalErrors | SemNoOpenFileErrorBox);
            try { Process.Start(psi).Dispose(); }
            finally { SetErrorMode(old); }
        }

        private const uint SemFailCriticalErrors = 0x0001, SemNoOpenFileErrorBox = 0x8000;
        [System.Runtime.InteropServices.DllImport("kernel32.dll")] private static extern uint SetErrorMode(uint mode);
    }

    /// <summary>The OpenXR runtime Windows will hand the game (the Khronos ActiveRuntime key).</summary>
    public static class OpenXr
    {
        public sealed class Runtime
        {
            public string Name;
            public string ManifestPath;
            public bool ManifestExists;
        }

        public static Runtime Active()
        {
            foreach (var view in new[] { RegistryView.Registry64, RegistryView.Registry32 })
            {
                try
                {
                    using (var hk = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, view))
                    using (var k = hk.OpenSubKey(@"SOFTWARE\Khronos\OpenXR\1"))
                    {
                        var path = k?.GetValue("ActiveRuntime") as string;
                        if (string.IsNullOrEmpty(path)) continue;
                        var r = new Runtime { ManifestPath = path, ManifestExists = File.Exists(path) };
                        r.Name = NameFromManifest(path);
                        return r;
                    }
                }
                catch (Exception) { }
            }
            return null;
        }

        private static string NameFromManifest(string path)
        {
            string name = null;
            try
            {
                if (File.Exists(path))
                    name = Json.Str(Json.Obj(Json.Parse(File.ReadAllText(path)), "runtime"), "name");
            }
            catch (Exception) { }
            var p = path.ToLowerInvariant();
            if (p.Contains("steamvr")) return "SteamVR";
            if (p.Contains("oculus") || p.Contains("meta")) return "Meta Quest Link";
            if (p.Contains("virtualdesktop") || p.Contains("vdxr")) return "Virtual Desktop (VDXR)";
            if (p.Contains("mixedreality") || p.Contains("wmr")) return "Windows Mixed Reality";
            if (p.Contains("pico")) return "PICO Connect";
            if (p.Contains("varjo")) return "Varjo";
            return string.IsNullOrEmpty(name) ? Path.GetFileNameWithoutExtension(path) : name;
        }
    }
}
