using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

namespace BMVR.Launcher.Core
{
    /// <summary>
    /// The player's VR\config.txt: only the settings they changed, one Key=value per line. Written the way the mod's
    /// panel writes it (src/vr_settings_panel.cpp WriteConfigValues): a value replaces the key's first line or is appended,
    /// a key back at its default loses its line, every other line stays as it was. The game reads the file once at start
    /// and its panel writes it while running, so the launcher changes it only while the game is closed.
    /// </summary>
    public static class UserConfig
    {
        /// <summary>The mod's UserConfigHeader (src/bmvr_flags.cpp), for a file the launcher creates: with it the mod knows
        /// the file is a player file and not an old full one to migrate.</summary>
        private const string Header =
            "# Black Mesa VR: only the settings you changed (the VR panel writes here too).\r\n" +
            "# The settings only this file holds, explained: VR\\config.example.txt\r\n" +
            "# Read once at launch: quit the game fully before you edit this file.\r\n";

        /// <summary>Key -> value of each key's first line (comments and blank lines skipped).</summary>
        public static Dictionary<string, string> Read(string path)
        {
            var d = new Dictionary<string, string>(StringComparer.Ordinal);
            if (!File.Exists(path)) return d;
            foreach (var raw in File.ReadAllLines(path))
            {
                var line = raw.Trim();
                if (line.Length == 0 || line[0] == '#' || line.StartsWith("//", StringComparison.Ordinal)) continue;
                int eq = line.IndexOf('=');
                if (eq <= 0) continue;
                var key = line.Substring(0, eq).Trim();
                if (!d.ContainsKey(key)) d[key] = line.Substring(eq + 1).Trim();
            }
            return d;
        }

        /// <summary>Sets <paramref name="key"/> to <paramref name="value"/>, or removes its lines when value is null.</summary>
        public static void Set(string path, string key, string value)
        {
            var text = File.Exists(path) ? File.ReadAllText(path) : "";
            if (text.Length == 0)
            {
                if (value == null) return;
                text = Header;
            }
            var eol = text.Contains("\r\n") ? "\r\n" : "\n";
            var lines = text.Split('\n').ToList();   // each keeps its '\r'
            bool trailing = text.EndsWith("\n", StringComparison.Ordinal);
            if (trailing) lines.RemoveAt(lines.Count - 1);
            string want = key + "=";
            if (value == null) lines.RemoveAll(l => l.StartsWith(want, StringComparison.Ordinal));
            else
            {
                int i = lines.FindIndex(l => l.StartsWith(want, StringComparison.Ordinal));
                if (i >= 0) lines[i] = want + value + (lines[i].EndsWith("\r", StringComparison.Ordinal) ? "\r" : "");
                else
                {
                    int last = lines.Count - 1;
                    if (!trailing && last >= 0 && eol == "\r\n" && !lines[last].EndsWith("\r", StringComparison.Ordinal)) lines[last] += "\r";
                    lines.Add(want + value + (eol == "\r\n" ? "\r" : ""));
                    trailing = true;
                }
            }
            var sb = new StringBuilder();
            for (int i = 0; i < lines.Count; i++)
            {
                sb.Append(lines[i]);
                if (i < lines.Count - 1 || trailing) sb.Append('\n');
            }
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            FileUtil.WriteAtomic(path, sb.ToString());
            Log.Info("config.txt: " + (value == null ? key + " back to default" : want + value));
        }
    }
}
