using System;
using System.IO;
using System.Collections.Generic;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Threading;
using BMVR.Launcher.Core;
using Microsoft.Win32;

namespace BMVR.Launcher.UI.Pages
{
    /// <summary>PLAY: is everything ready, launch through Steam, live numbers while the game runs, the last session.</summary>
    public sealed class PlayPage : PageBase
    {
        private readonly PageHeader title = new PageHeader("");
        private readonly TextBlock subtitle = Ui.T("", 14, Ui.Text);
        private readonly Button launch;
        private readonly TextBlock launchText;
        private readonly Button launchBs;
        private readonly StackPanel launchRow;
        private readonly StackPanel checks = new StackPanel();
        private readonly Border updateBanner;
        private readonly TextBlock updateText = Ui.T("", 13.5, Ui.Text, wrap: true);
        private readonly Border liveCard, lastCard, checksCard;
        private readonly TextBlock launchHint;
        private readonly StatTile liveFps = new StatTile("Frame rate"), liveOnTime = new StatTile("On time"), liveP95 = new StatTile("p95 frame"), liveGpu = new StatTile("Render thread");
        private readonly TextBlock liveMap = Ui.T("", 12.5, Ui.Dim);
        private readonly StatTile lastOnTime = new StatTile("On time", 22), lastP95 = new StatTile("p95 frame", 22), lastTime = new StatTile("VR time", 22);
        private readonly TextBlock lastHead = Ui.T("", 12.5, Ui.Dim, wrap: true);
        private readonly DispatcherTimer live = new DispatcherTimer { Interval = TimeSpan.FromSeconds(5) };

        public PlayPage(AppState state) : base(state)
        {
            var p = new StackPanel { MaxWidth = 820, HorizontalAlignment = HorizontalAlignment.Left };
            p.Children.Add(title);
            p.Children.Add(subtitle.M(G.P(45), G.P(6), 0, G.P(20)));

            launch = MainWindow.DialogButton("Launch Black Mesa VR", "ENTER", true, Launch);
            launchText = (TextBlock)((StackPanel)launch.Content).Children[1];
            launchText.FontSize = G.P(26);
            launch.Height = G.P(68);
            launch.Padding = new Thickness(G.P(24), 0, G.P(30), 0);
            launchBs = MainWindow.DialogButton("Launch Blue Shift VR", "ENTER", true, LaunchBlueShift);
            ((TextBlock)((StackPanel)launchBs.Content).Children[1]).FontSize = G.P(26);
            launchBs.Height = G.P(68);
            launchRow = Ui.Row(launch, launchBs);
            p.Children.Add(launchRow);
            launchHint = Ui.T("Both start through Steam with your launch options. Blue Shift needs the Black Mesa: Blue Shift addon from the Steam Workshop.", 12.5, Ui.Dim);
            p.Children.Add(launchHint.M(2, 8, 0, G.P(20)));

            updateBanner = new Border
            {
                Background = new SolidColorBrush(Color.FromArgb(0xD0, 0x22, 0x22, 0x22)), BorderBrush = Ui.Orange, BorderThickness = new Thickness(G.P(8), 0, 0, 0),
                Padding = new Thickness(16, 12, 16, 12), Margin = new Thickness(0, 0, 0, 16), Visibility = Visibility.Collapsed,
            };
            var ub = Ui.Columns("*", "auto");
            ub.Children.Add(updateText.At(0, 0));
            var see = MainWindow.DialogButton("What's new", null, false, () => Win.Show("updates"));
            see.VerticalAlignment = VerticalAlignment.Center;
            see.Margin = new Thickness(16, 0, 0, 0);
            ub.Children.Add(see.At(0, 1));
            updateBanner.Child = ub;
            p.Children.Add(updateBanner);

            // Live numbers while the game runs.
            var lv = new StackPanel();
            var lh = Ui.Row(Ui.Dot(Ui.B("Good"), 8).M(0, 0, 8, 0), Ui.Label("Live from the game"), liveMap.M(12, 0, 0, 0));
            foreach (FrameworkElement c in lh.Children) c.VerticalAlignment = VerticalAlignment.Center;
            lv.Children.Add(lh);
            lv.Children.Add(Ui.Row(liveFps, liveOnTime, liveP95, liveGpu).M(0, 10, 0, 0));
            liveCard = Ui.Card(lv);
            liveCard.Margin = new Thickness(0, 0, 0, 16);
            liveCard.Visibility = Visibility.Collapsed;
            p.Children.Add(liveCard);

            var cs = new StackPanel();
            cs.Children.Add(Ui.Label("Before you launch").M(0, 0, 0, 8));
            cs.Children.Add(checks);
            checksCard = Ui.Card(cs);
            checksCard.Margin = new Thickness(0, 0, 0, 12);
            p.Children.Add(checksCard);

            var ls = new StackPanel();
            var lhRow = Ui.Columns("*", "auto");
            lhRow.Children.Add(Ui.Label("Last session").At(0, 0));
            lhRow.Children.Add(Ui.Flat(G.Bold("Performance ›", 13, null), () => Win.Show("performance")).At(0, 1));
            ls.Children.Add(lhRow);
            ls.Children.Add(lastHead.M(0, 2, 0, 6));
            ls.Children.Add(Ui.Row(lastOnTime, lastP95, lastTime));
            lastCard = Ui.Card(ls);
            p.Children.Add(lastCard);

            Children.Add(Ui.Scroll(p));

            live.Tick += (s, e) => { if (Win != null && Win.IsActive) RefreshLive(); };   // no log reads while the launcher is behind the game
            state.ModChanged += Refresh;
            state.GameRunningChanged += Refresh;
            state.UpdatesChanged += RefreshUpdate;
            state.SessionsChanged += RefreshLast;
            state.SessionsChanged += () => Dispatcher.BeginInvoke(new Action(ArrangeLaunch));   // after the window has read the new last game
        }

        public override IEnumerable<FooterHint> Hints => State.GameRunning
            ? new[] { new FooterHint(RunningName + " is running") }
            : new[] { new FooterHint("Start your OpenXR runtime first"), BlueShiftFirst ? new FooterHint("Launch Blue Shift VR", "ENTER", LaunchBlueShift) : new FooterHint(launchText.Text, "ENTER", Launch), new FooterHint("Quit", "ESC", () => Win.Close()) };

        public override void OnShown() { Refresh(); RefreshUpdate(); RefreshLast(); }
        public override void OnHidden() => live.Stop();
        public override void OnWindowActivated() { if (State.GameRunning) RefreshLive(); }

        private void Refresh()
        {
            var mod = State.Mod;
            if (mod == null) { title.Title = "FIND BLACK MESA"; subtitle.Text = "The launcher could not find Black Mesa in your Steam libraries."; }
            else if (State.GameRunning) { title.Title = RunningName.ToUpperInvariant() + " IS RUNNING"; subtitle.Text = "Have fun. The session is saved to PERFORMANCE when the game closes."; }
            else if (State.InstalledRelease == null) { title.Title = "INSTALL BLACK MESA VR"; subtitle.Text = "Black Mesa was found, but the VR mod is not in its folder yet."; }
            else
            {
                title.Title = "READY TO LAUNCH";
                var rt = OpenXr.Active();
                subtitle.Text = "Black Mesa VR " + State.InstalledRelease + (rt != null ? "   ·   " + rt.Name : "");
            }

            launch.IsEnabled = mod != null && !State.GameRunning && State.InstalledRelease != null;
            bool bs = mod != null && Steam.HasBlueShift(mod.GameDir);
            launchBs.IsEnabled = launch.IsEnabled && bs;
            launchBs.Visibility = mod != null && State.InstalledRelease != null && !State.GameRunning ? Visibility.Visible : Visibility.Collapsed;
            launchBs.ToolTip = bs ? "Starts Blue Shift through Steam, from the folder the game's addon list uses (your Workshop copy)." : "Subscribe to Black Mesa: Blue Shift on the Steam Workshop and let Steam download it, then this button works.";
            ToolTipService.SetShowOnDisabled(launchBs, true);
            launchText.Text = State.GameRunning ? "RUNNING" : "LAUNCH BLACK MESA VR";
            if (mod != null && State.InstalledRelease == null)
            {
                launch.IsEnabled = true;
                launchText.Text = "INSTALL BLACK MESA VR";
            }
            ArrangeLaunch();
            liveCard.Visibility = State.GameRunning ? Visibility.Visible : Visibility.Collapsed;
            // While the game runs the checks and the launch hint say nothing new: the live numbers take their place, so the
            // page still fits without scrolling.
            checksCard.Visibility = launchHint.Visibility = State.GameRunning ? Visibility.Collapsed : Visibility.Visible;
            if (State.GameRunning) { RefreshLive(); live.Start(); } else live.Stop();
            Win?.RefreshHints();
            RefreshChecks(mod);
        }

        /// <summary>Blue Shift was played last and can start now: its button goes first and takes Enter.</summary>
        private bool BlueShiftFirst => GameUi.BlueShift && launchBs.IsEnabled && launchBs.Visibility == Visibility.Visible;

        /// <summary>Order of the two launch buttons, and which one shows the ENTER key (none while the game runs).</summary>
        private void ArrangeLaunch()
        {
            bool bsFirst = BlueShiftFirst;
            var first = bsFirst ? launchBs : launch;
            var second = bsFirst ? launch : launchBs;
            if (!ReferenceEquals(launchRow.Children[0], first)) { launchRow.Children.Clear(); launchRow.Children.Add(first); launchRow.Children.Add(second); }
            first.Margin = new Thickness(0);
            second.Margin = new Thickness(G.P(16), 0, 0, 0);
            foreach (var b in new[] { launch, launchBs })
            {
                bool key = ReferenceEquals(b, first) && !State.GameRunning;
                ((StackPanel)b.Content).Children[0].Visibility = key ? Visibility.Visible : Visibility.Collapsed;
                b.Padding = new Thickness(G.P(key ? 24 : 30), 0, G.P(30), 0);
            }
            if (State.GameRunning && State.Mod != null) title.Title = RunningName.ToUpperInvariant() + " IS RUNNING";   // the game may be known only now
            Win?.RefreshHints();
        }

        private int checksRun;

        /// <summary>The checks read and hash the DLL copies and parse Steam's localconfig.vdf (a few hundred ms): off the UI
        /// thread, so the page shows at once; the last results stay up until the new ones are in.</summary>
        private async void RefreshChecks(ModInstall mod)
        {
            int run = ++checksRun;
            var sw = System.Diagnostics.Stopwatch.StartNew();
            List<Check> list;
            try { list = await System.Threading.Tasks.Task.Run(() => Preflight.Run(mod)); }
            catch (Exception e) { Log.Error("preflight", e); return; }
            if (run != checksRun) return;   // a newer refresh started meanwhile
            if (sw.ElapsedMilliseconds > 300) Log.Info("Preflight checks took " + sw.ElapsedMilliseconds + " ms");
            checks.Children.Clear();
            foreach (var c in list)
            {
                var row = Ui.Columns("22", "*", "auto");
                row.Margin = new Thickness(0, 3, 0, 3);
                row.Children.Add(Ui.Dot(CheckLook.Color(c.State)).M(0, 6, 0, 0).At(0, 0));
                var txt = Ui.Stack(G.Bold(c.Title, G.P(21), Ui.Text), Ui.T(c.Detail, 12.5, Ui.Dim, wrap: true).M(0, 2, 0, 0));
                row.Children.Add(txt.At(0, 1));
                var act = ActionButton(c);
                if (act != null) { act.VerticalAlignment = VerticalAlignment.Center; act.Margin = new Thickness(14, 0, 0, 0); row.Children.Add(act.At(0, 2)); }
                checks.Children.Add(row);
            }
        }

        private Button ActionButton(Check c)
        {
            switch (c.Action)
            {
                case Preflight.ActLocate: return MainWindow.DialogButton("Locate bms.exe", null, false, Locate);
                case Preflight.ActInstall: return MainWindow.DialogButton("Get it", null, false, () => Win.Show("updates"));
                case Preflight.ActRepair: return MainWindow.DialogButton("Repair", null, false, Repair);
                case Preflight.ActCopyOptions: return MainWindow.DialogButton("Copy options", null, false, CopyOptions);
                case Preflight.ActOpenXr: return MainWindow.DialogButton("How to", null, false, OpenXrHelp);
                case Preflight.ActStartSteam: return MainWindow.DialogButton("Start Steam", null, false, () => FileUtil.OpenUrl("steam://open/main"));
            }
            return null;
        }

        private void Locate()
        {
            var dlg = new OpenFileDialog { Title = "Find bms.exe in your Black Mesa folder", Filter = "Black Mesa (bms.exe)|bms.exe", CheckFileExists = true };
            if (dlg.ShowDialog(Win) == true)
            {
                State.SetGameDir(System.IO.Path.GetDirectoryName(dlg.FileName));
                Refresh();
            }
        }

        private async void Repair()
        {
            try
            {
                State.Mod.RepairCopies();
                Win.Toast("All three copies of d3d9.dll are the same again");
            }
            catch (Exception e) { await Win.Dialog("Could not repair", e.Message, "OK"); }
            Refresh();
        }

        private async void CopyOptions()
        {
            var cur = Steam.UserLaunchOptions().FirstOrDefault()?.Options ?? "";
            var merged = Preflight.MergedOptions(cur);
            try { Clipboard.SetText(merged); } catch (Exception) { }
            var body = Ui.Stack(
                Ui.Para("These launch options are on your clipboard (your own options kept, the missing ones added):", Ui.Text),
                new TextBox { Text = merged, IsReadOnly = true, Margin = new Thickness(0, 10, 0, 10), FontFamily = new FontFamily("Consolas") },
                Ui.Para("In Steam: right-click Black Mesa → Properties → General → Launch Options, select all and paste. -enabledxvk makes the game load the mod whatever renderer its video menu shows."));
            if (await Win.Dialog("Launch options", body, "Open Black Mesa in Steam", "Close") == 0)
                FileUtil.OpenUrl("steam://nav/games/details/" + Steam.AppId);
            Refresh();
        }

        private async void OpenXrHelp()
        {
            await Win.Dialog("Pick one OpenXR runtime",
                "Start it before the game.\n\n" +
                "SteamVR: SteamVR → Settings → OpenXR → Set SteamVR as OpenXR runtime.\n" +
                "Meta Link (Quest): the Meta Quest Link app → Settings → General → OpenXR Runtime → Set as active.\n" +
                "Virtual Desktop: Streamer → Options → OpenXR Runtime = VDXR (\"SteamVR\" there shows the world upside down).\n" +
                "Windows Mixed Reality: uses the Windows Mixed Reality OpenXR runtime.", "OK");
            Refresh();
        }

        private async void Launch()
        {
            if (State.GameRunning || !launch.IsEnabled) return;
            if (State.InstalledRelease == null) { Win.Show("updates"); return; }
            var mod = State.Mod;
            var fails = (await System.Threading.Tasks.Task.Run(() => Preflight.Run(mod))).Where(c => c.State == CheckState.Fail).ToList();
            if (fails.Count > 0)
            {
                var r = await Win.Dialog("Launch anyway?", "Not everything is ready:\n\n" + string.Join("\n", fails.Select(f => "•  " + f.Title)) + "\n\nThe game may start on the desktop without VR.", "Launch anyway", "Cancel");
                if (r != 0) return;
            }
            try
            {
                Steam.LaunchGame();
                Played(false);
                Win.Toast("Starting Black Mesa through Steam…");
                if (State.Prefs.CloseOnLaunch) Win.WindowState = WindowState.Minimized;
            }
            catch (Exception e) { await Win.Dialog("Could not start Steam", e.Message, "OK"); }
        }

        /// <summary>The window takes the launched game's colours and its last chapter picture at once (the picture is updated again when the session is
        /// saved).</summary>
        private void Played(bool blueShift)
        {
            GameUi.BlueShift = blueShift;
            State.Launched = blueShift;
            Win?.ShowWallpaperFor(blueShift);
        }

        private async void LaunchBlueShift()
        {
            if (State.GameRunning || State.Mod == null || !launchBs.IsEnabled) return;
            var mod = State.Mod;
            var fails = (await System.Threading.Tasks.Task.Run(() => Preflight.Run(mod))).Where(c => c.State == CheckState.Fail).ToList();
            if (fails.Count > 0 && await Win.Dialog("Launch anyway?", "Not everything is ready:\n\n" + string.Join("\n", fails.Select(f => "•  " + f.Title)) + "\n\nThe game may start on the desktop without VR.", "Launch anyway", "Cancel") != 0) return;
            try
            {
                Steam.LaunchBlueShift(State.Mod.GameDir);
                Played(true);
                Win.Toast("Starting Blue Shift through Steam…");
                if (State.Prefs.CloseOnLaunch) Win.WindowState = WindowState.Minimized;
            }
            catch (Exception e) { await Win.Dialog("Could not start Blue Shift", e.Message, "OK"); }
        }

        private static string RunningName => GameUi.BlueShift ? "Blue Shift" : "Black Mesa";
        private string liveMapSeen;

        private void RefreshLive()
        {
            if (State.Mod == null) return;
            var w = SessionStore.LiveWindow(State.Mod.SessionPath, out var map);
            // Until the game rewrites its log (a few seconds in) the file is the last session's: not live.
            try { if (State.GameStartedAt is DateTime started && File.GetLastWriteTime(State.Mod.SessionPath) < started.AddSeconds(-5)) { w = null; map = null; } }
            catch (Exception) { }
            // The map (and its picture) as soon as the game logs it; the numbers start about 10 s after VR does.
            if (!string.IsNullOrEmpty(map) && map != liveMapSeen) { liveMapSeen = map; Win?.ShowWallpaperForMap(map, map.StartsWith("bs_", StringComparison.OrdinalIgnoreCase)); ArrangeLaunch(); }
            if (w == null)
            {
                liveMap.Text = string.IsNullOrEmpty(map) ? "waiting for the game…" : map + "   ·   numbers in a few seconds";
                liveFps.Set("–"); liveOnTime.Set("–"); liveP95.Set("–"); liveGpu.Set("–");
                return;
            }
            liveMap.Text = map ?? "";
            liveFps.Set(w.HasBudget ? w.Fps.ToString("0") : "–", w.Hz > 0 ? "headset " + w.Hz + " Hz" : null);
            liveOnTime.Set(w.OnTimePct.ToString("0") + " %", "frames ≤ " + w.BudgetMs.ToString("0.0") + " ms", Rate(w.OnTimePct));
            liveP95.Set(w.P95.ToString("0.0") + " ms", "p99 " + w.P99.ToString("0.0") + " ms");
            liveGpu.Set(w.HasBudget ? w.RenderPct.ToString("0") + " %" : "–", w.HasBudget ? "busy share" : null);
        }

        public static Brush Rate(double onTime) => onTime >= 95 ? Ui.B("Good") : onTime >= 75 ? Ui.B("Warn") : Ui.B("Bad");

        private void RefreshUpdate()
        {
            var u = State.Updates;
            if (u != null && u.UpdateAvailable)
            {
                var n = u.Newer[0];
                updateText.Text = (State.InstalledRelease == null ? "Latest release: " : "New release: ") + n.Tag + "  ·  " + n.Title;
                updateBanner.Visibility = Visibility.Visible;
            }
            else updateBanner.Visibility = Visibility.Collapsed;
        }

        private void RefreshLast()
        {
            var s = State.Sessions.FirstOrDefault();
            if (s == null) { lastCard.Visibility = Visibility.Collapsed; return; }
            lastCard.Visibility = Visibility.Visible;
            lastHead.Text = s.Start.ToString("dddd d MMM, HH:mm") + "   ·   " + s.Game + "   ·   " + s.Release + (s.Maps.Count > 0 ? "   ·   " + string.Join(", ", s.Maps.Distinct().Take(4)) : "")
                + (s.Crashed ? "   ·   crash note written" : "");
            if (s.HasPerf)
            {
                lastOnTime.Set(s.OnTimePct.ToString("0") + " %", s.Hz > 0 ? "at " + s.Hz + " Hz" : null, Rate(s.OnTimePct));
                lastP95.Set(s.P95.ToString("0.0") + " ms", "p99 " + s.P99.ToString("0.0") + " ms");
                lastTime.Set(s.VrTime.TotalMinutes >= 60 ? s.VrTime.ToString(@"h\:mm") + " h" : Math.Max(1, (int)s.VrTime.TotalMinutes) + " min", s.StutterWindows > 0 ? s.StutterWindows * 10 + " s below 75 %" : "steady");
            }
            else { lastOnTime.Set("–"); lastP95.Set("–"); lastTime.Set("–", "no VR frames logged"); }
        }
    }
}
