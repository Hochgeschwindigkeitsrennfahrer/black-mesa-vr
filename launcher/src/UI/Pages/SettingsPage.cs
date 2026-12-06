using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using BMVR.Launcher.Core;

namespace BMVR.Launcher.UI.Pages
{
    /// <summary>
    /// SETTINGS: the few VR settings the in-VR panel does not have (they size the eye images, so the game reads them only
    /// at start), written to VR\config.txt like the panel does (UserConfig), and the launcher's own options.
    /// Never a setting the panel has: the panel stays the one place for those.
    /// </summary>
    public sealed class SettingsPage : PageBase
    {
        private readonly OptionsList list = new OptionsList { MaxWidth = 780 };

        public SettingsPage(AppState state) : base(state)
        {
            RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            RowDefinitions.Add(new RowDefinition());
            Children.Add(new PageHeader("Settings").At(0));
            list.Margin = new Thickness(0, G.P(24), 0, 0);
            Children.Add(list.At(1));
            state.GameRunningChanged += () => { if (IsVisible) OnShown(); };
            state.ModChanged += () => { if (IsVisible) OnShown(); };
        }

        public override IEnumerable<FooterHint> Hints => new[]
        {
            new FooterHint(State.GameRunning ? "Close the game to change the VR settings" : "VR settings apply at the next game start"),
        };

        public override bool OnKey(Key k) => list.Key(k);

        // ------------------------------------------------------------------ the VR settings (VR\config.txt keys, defaults as in the mod)

        private static readonly double[] Scales = Enumerable.Range(10, 31).Select(i => i * 0.05).ToArray();   // 0.50 .. 2.00

        private static string Num(double v) => v.ToString("0.##", CultureInfo.InvariantCulture);
        private static string ScaleName(double v) => v.ToString("0.00", CultureInfo.InvariantCulture) + "×" + (Math.Abs(v - 1) < 0.001 ? " (recommended)" : "");

        public override void OnShown()
        {
            list.Clear();
            var mod = State.Mod;
            bool running = State.GameRunning;
            var cfg = mod != null ? UserConfig.Read(mod.ConfigPath) : new Dictionary<string, string>();

            list.Separator("VR");
            var last = State.Sessions.FirstOrDefault(s => s.EyeSize != null);
            list.AddElement(Ui.Para(
                (running ? "Close the game to change these: it reads them once at start, and its VR panel writes the same file. "
                         : "Read once at the next game start. ")
                + "Everything else is in the VR settings panel in the headset (hold Triangle / Y)."
                + (last != null ? "\nLast game: " + last.EyeSize + " per eye" + (last.RenderScale != null ? " at render scale " + last.RenderScale : "") + "." : ""),
                Ui.Text, 13).M(2, 0, 0, G.P(16)));

            var scaleNames = Scales.Select(ScaleName).ToArray();
            Add(Number(cfg, "RenderScale", "Render scale", Scales, scaleNames, 1.0, null,
                "Multiplier on the per-eye size your VR runtime recommends. Lower (0.75) when the GPU cannot keep up; above 1.0 is "
                + "supersampling: sharper, less shimmer, costs GPU."), running, mod);
            Add(Number(cfg, "RenderScale.bshift", "Render scale in Blue Shift", Scales, scaleNames, null, "Same as Black Mesa",
                "Blue Shift only (heavier glass and reflections): its own render scale, or the same as Black Mesa."), running, mod);
            Add(Choice(cfg, "OpenXRHelperDownsample", "Shrink a large eye image", new[] { "", "box" }, new[] { "By the VR runtime", "Box filter" }, "",
                "With render scale above 1.0: the box filter averages the large eye image down to the headset's size before it is sent "
                + "(cleaner edges, less shimmer). By the VR runtime: the large image is sent and the runtime scales it."), running, mod);
            Add(Number(cfg, "ReflectionRtScale", "Reflection resolution", new[] { 0, 0.25, 0.5, 0.75, 1.0 },
                new[] { "Game default (1024²)", "0.25× eye", "0.5× eye", "0.75× eye", "1.0× eye" }, 0.5, null,
                "Water and mirror-floor reflections as a fraction of the eye size. The game's fixed 1024 × 1024 shimmers at floor and wall "
                + "edges in a headset; larger costs GPU in rooms with big reflective floors."), running, mod);
            Add(Choice(cfg, "DesktopEye", "Eye on the desktop window", new[] { "right", "left" }, new[] { "Right", "Left" }, "right",
                "The eye shown in the game's desktop window (and in streams and recordings)."), running, mod);

            list.Separator("Launcher");
            list.Add(Opt.Toggle("Check for updates at start", State.Prefs.CheckOnStart, v => Save(() => State.Prefs.CheckOnStart = v),
                "Look for a new release on GitHub each time the launcher opens. It only tells you: you download and install it yourself."));
            list.Add(Opt.Toggle("Minimise when the game starts", State.Prefs.CloseOnLaunch, v => Save(() => State.Prefs.CloseOnLaunch = v)));
            list.Add(Opt.Toggle("Menu sounds", State.Prefs.MenuSounds, v => Save(() => { State.Prefs.MenuSounds = v; Sfx.Enabled = v; Win?.RefreshSoundButton(); }),
                "Black Mesa's own hover and click sounds."));
        }

        private void Save(Action a) { a(); State.Prefs.Save(); }

        private void Add(OptionRow row, bool running, ModInstall mod)
        {
            if (running || mod == null) row.Disabled = true;
            list.Add(row);
        }

        /// <summary>A number setting from a list. <paramref name="def"/> null: the key is unset by default (shown as <paramref name="unsetName"/>, first entry).</summary>
        private OptionRow Number(Dictionary<string, string> cfg, string key, string label, double[] values, string[] names, double? def, string unsetName, string desc)
        {
            var allValues = def == null ? new double?[] { null }.Concat(values.Select(v => (double?)v)).ToArray() : values.Select(v => (double?)v).ToArray();
            var allNames = def == null ? new[] { unsetName }.Concat(names).ToArray() : names;
            var sel = new SelectInput(allNames);
            OptionRow row = null;
            double? current = def;
            if (cfg.TryGetValue(key, out var raw) && double.TryParse(raw, NumberStyles.Float, CultureInfo.InvariantCulture, out var parsed)) current = parsed;
            int idx = Array.FindIndex(allValues, v => v == null ? current == null : current != null && Math.Abs(v.Value - current.Value) < 0.001);
            if (idx >= 0) sel.Index = idx; else sel.ShowCustom(raw);   // a value typed into the file by hand
            void Apply(int i)
            {
                var v = allValues[i];
                bool isDefault = def == null ? v == null : v != null && Math.Abs(v.Value - def.Value) < 0.001;
                Write(key, isDefault ? null : Num(v.Value));
                row.Changed = !isDefault;
            }
            sel.Changed += Apply;
            row = new OptionRow(label, sel, desc, () => { sel.Index = Array.FindIndex(allValues, v => def == null ? v == null : v != null && Math.Abs(v.Value - def.Value) < 0.001); Write(key, null); row.Changed = false; });
            row.Changed = cfg.ContainsKey(key) && (def == null || current == null || Math.Abs(current.Value - def.Value) >= 0.001);
            return row;
        }

        private OptionRow Choice(Dictionary<string, string> cfg, string key, string label, string[] values, string[] names, string def, string desc)
        {
            var sel = new SelectInput(names);
            OptionRow row = null;
            cfg.TryGetValue(key, out var raw);
            int idx = Array.FindIndex(values, v => string.Equals(v, raw ?? def, StringComparison.OrdinalIgnoreCase));
            if (idx >= 0) sel.Index = idx; else sel.ShowCustom(raw);
            sel.Changed += i => { Write(key, values[i] == def ? null : values[i]); row.Changed = values[i] != def; };
            row = new OptionRow(label, sel, desc, () => { sel.Index = Array.IndexOf(values, def); Write(key, null); row.Changed = false; });
            row.Changed = raw != null && !string.Equals(raw, def, StringComparison.OrdinalIgnoreCase);
            return row;
        }

        private void Write(string key, string value)
        {
            var mod = State.Mod;
            if (mod == null || State.GameRunning) return;
            try { UserConfig.Set(mod.ConfigPath, key, value); }
            catch (Exception e)
            {
                Log.Error("config.txt " + key, e);
                Win?.Toast("Could not write config.txt: " + e.Message, true);
            }
        }
    }
}
