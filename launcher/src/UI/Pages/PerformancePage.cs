using System;
using System.Collections.Generic;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using BMVR.Launcher.Core;

namespace BMVR.Launcher.UI.Pages
{
    /// <summary>
    /// PERFORMANCE: past sessions, kept by the launcher from each game start's bmvr_session.jsonl (the mod writes a frame-time
    /// summary every 10 s). A list on the left, the picked session's chart, numbers and maps on the right.
    /// </summary>
    public sealed class PerformancePage : PageBase
    {
        private readonly StackPanel list = new StackPanel();
        private readonly StackPanel detail = new StackPanel();
        private readonly FrameChart chart = new FrameChart();
        private readonly TextBlock hoverText = Ui.T("", 12, Ui.Dim, wrap: true);
        private SessionSummary picked;

        public PerformancePage(AppState state) : base(state)
        {
            RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            RowDefinitions.Add(new RowDefinition());
            Children.Add(Ui.Stack(new PageHeader("Performance"),
                Ui.T("Every game start is kept here from the mod's session record (bmvr_session.jsonl), also when the game was started without the launcher.", 12.5, Ui.Dim, wrap: true).M(G.P(45), G.P(10), 0, 0)).At(0));

            var g = Ui.Columns("300", "20", "*");
            g.Margin = new Thickness(0, G.P(20), 0, 0);
            g.Children.Add(Ui.Scroll(list).At(0, 0));
            g.Children.Add(Ui.Scroll(detail).At(0, 2));
            Children.Add(g.At(1));

            chart.Hovered += w => hoverText.Text = w == null ? "Bars: share of frames on time per 10 s (green ≥ 95 %, yellow ≥ 75 %). White line: p95 frame time against the budget."
                : $"{(w.Map ?? "").PadRight(1)}   on time {w.OnTimePct:0.0} %   p50 {w.P50:0.0} ms   p95 {w.P95:0.0} ms   p99 {w.P99:0.0} ms   max {w.Max:0.0} ms"
                  + (w.HasBudget ? $"   {w.Fps:0} fps   render thread {w.RenderPct:0} %   main CPU {w.MainCpuMs:0.0} ms" : "");
            state.SessionsChanged += () => { if (IsVisible) Build(); };
        }

        public override IEnumerable<FooterHint> Hints => new[]
        {
            new FooterHint("Hover the chart for each 10 s"),
            new FooterHint("Sessions folder", "F3", () => FileUtil.OpenInExplorer(AppPaths.Sessions)),
            picked != null ? new FooterHint("Delete session", "DEL", () => Delete(picked)) : null,
        };

        public override bool OnKey(Key k)
        {
            var s = State.Sessions;
            if ((k != Key.Down && k != Key.Up) || s.Count == 0) return false;
            int i = picked == null ? -1 : s.FindIndex(x => x.Id == picked.Id);
            int j = Math.Max(0, Math.Min(s.Count - 1, i + (k == Key.Down ? 1 : -1)));
            if (j != i) { Sfx.Focus(); picked = s[j]; Build(); }
            return true;
        }

        public override void OnShown()
        {
            State.ArchiveLatest(null);
            Build();
        }

        private void Build()
        {
            list.Children.Clear();
            var sessions = State.Sessions;
            if (sessions.Count == 0)
            {
                detail.Children.Clear();
                detail.Children.Add(Ui.Card(Ui.Para("No sessions yet. Play a round in VR: when the game closes, its frame times show up here.", Ui.Text)));
                return;
            }
            if (picked == null || !sessions.Any(s => s.Id == picked.Id)) picked = sessions[0];
            DateTime? lastDay = null;
            foreach (var s in sessions)
            {
                if (lastDay != s.Start.Date)
                {
                    lastDay = s.Start.Date;
                    list.Children.Add(Ui.Label(s.Start.Date == DateTime.Today ? "Today" : s.Start.Date == DateTime.Today.AddDays(-1) ? "Yesterday" : s.Start.ToString("dddd d MMMM")).M(4, list.Children.Count == 0 ? 0 : 12, 0, 4));
                }
                list.Children.Add(SessionItem(s));
            }
            ShowDetail(picked);
            Win?.RefreshHints();
        }

        /// <summary>A session as an option row: orange border and text when picked, the border on hover.</summary>
        private FrameworkElement SessionItem(SessionSummary s)
        {
            bool sel = picked != null && s.Id == picked.Id;
            var g = Ui.Columns("*", "auto");
            var title = G.Bold(s.Start.ToString("HH:mm") + "  " + (s.Maps.Count > 0 ? s.Maps.Last() : s.Game), G.P(21), sel ? Ui.Orange : Ui.Text);
            title.TextTrimming = TextTrimming.CharacterEllipsis;
            var sub = Ui.T((s.NewerFormat ? "newer mod: update the launcher" : s.HasPerf ? Math.Max(1, (int)s.VrTime.TotalMinutes) + " min in VR" : "no VR frames") + "  ·  " + s.Release + (s.Crashed ? "  ·  crash" : ""), 11.5, Ui.Dim);
            g.Children.Add(Ui.Stack(title, sub).M(G.P(18), 6, 8, 6).At(0, 0));
            if (s.HasPerf)
            {
                var pct = G.Bold(s.OnTimePct.ToString("0") + "%", G.P(22), PlayPage.Rate(s.OnTimePct));
                pct.Margin = new Thickness(0, 0, G.P(16), 0);
                g.Children.Add(pct.At(0, 1));
            }
            var frame = new Border { BorderBrush = Ui.Orange, BorderThickness = new Thickness(2), Opacity = sel ? 1 : 0 };
            var host = new Grid { Margin = new Thickness(0, 0, 0, G.P(8)), Cursor = Cursors.Hand, Background = Brushes.Transparent };
            host.Children.Add(new Border { Background = Ui.B("RowBg"), BorderBrush = Ui.B("RowLine"), BorderThickness = new Thickness(1) });
            host.Children.Add(frame);
            host.Children.Add(g);
            host.MouseEnter += (o, e) => { if (!sel) { frame.Opacity = 0.6; Sfx.Focus(); } };
            host.MouseLeave += (o, e) => { if (!sel) frame.Opacity = 0; };
            host.MouseLeftButtonUp += (o, e) => { if (!sel) { Sfx.Click(); picked = s; Build(); } };
            return host;
        }

        private void ShowDetail(SessionSummary s)
        {
            detail.Children.Clear();
            var head = Ui.Columns("*", "auto");
            head.Children.Add(Ui.Stack(
                G.Bold(s.Start.ToString("dddd d MMMM yyyy, HH:mm") + " – " + s.End.ToString("HH:mm"), G.P(26), Ui.Text),
                Ui.T(string.Join("   ·   ", new[] { s.Game, s.Release + (s.Commit != null ? " (" + s.Commit + ")" : ""), s.Runtime, s.Controller != null ? "controller " + s.Controller : null }.Where(x => !string.IsNullOrEmpty(x))), 12, Ui.Dim, wrap: true)
            ).At(0, 0));
            var acts = Ui.Row(
                MainWindow.DialogButton("Open log", null, false, () => FileUtil.OpenInExplorer(System.IO.Path.Combine(SessionStore.FolderOf(s), "bmvr_log.txt"))).Tip("Show this session's bmvr_log.txt"));
            acts.VerticalAlignment = VerticalAlignment.Top;
            head.Children.Add(acts.At(0, 1));
            detail.Children.Add(head);

            if (s.NewerFormat)
                detail.Children.Add(Ui.Para("This game start was recorded by a newer mod, in a format this launcher does not read. "
                    + "The launcher comes in the mod's release zip: copy the new BMVR-Launcher.exe over this one.", Ui.B("Warn")).M(0, 16, 0, 0));
            if (s.HasPerf)
            {
                var stats = new WrapPanel { Margin = new Thickness(0, 16, 0, 12) };
                void Add(string label, string v, string sub, Brush c = null) { var t = new StatTile(label, 24); t.Set(v, sub, c); t.Margin = new Thickness(0, 0, 32, 8); stats.Children.Add(t); }
                Add("On time", s.OnTimePct.ToString("0.0") + " %", s.Hz > 0 ? "of frames at " + s.Hz + " Hz" : null, PlayPage.Rate(s.OnTimePct));
                Add("p50 / p95", s.P50.ToString("0.0") + " / " + s.P95.ToString("0.0"), "ms per frame");
                Add("p99", s.P99.ToString("0.0") + " ms", "worst 10 s: " + s.WorstP99.ToString("0.0") + " ms");
                if (s.Fps > 0) Add("Frame rate", s.Fps.ToString("0"), "render thread busy " + s.RenderPct.ToString("0") + " %");
                Add("VR time", s.VrTime.TotalMinutes >= 60 ? s.VrTime.ToString(@"h\:mm") + " h" : Math.Max(1, (int)s.VrTime.TotalMinutes) + " min", s.StutterWindows > 0 ? s.StutterWindows * 10 + " s below 75 % on time" : "no rough stretches", s.StutterWindows > 0 ? Ui.B("Warn") : null);
                detail.Children.Add(stats);
                // The chart and its caption live across pickings: take them off the last card first.
                (chart.Parent as Panel)?.Children.Remove(chart);
                (hoverText.Parent as Panel)?.Children.Remove(hoverText);
                var cc = Ui.Stack(chart, hoverText.M(0, 8, 0, 0));
                chart.Set(s.Windows);
                hoverText.Text = "Bars: share of frames on time per 10 s (green ≥ 95 %, yellow ≥ 75 %). White line: p95 frame time against the budget.";
                detail.Children.Add(Ui.Card(cc, new Thickness(12, 14, 16, 12)));

                var maps = s.ByMap();
                if (maps.Count > 0)
                {
                    var mp = new StackPanel();
                    mp.Children.Add(Ui.Label("Maps, roughest first").M(0, 0, 0, 6));
                    foreach (var m in maps)
                    {
                        var r = Ui.Columns("170", "*", "90", "90");
                        r.Margin = new Thickness(0, 3, 0, 3);
                        r.Children.Add(Ui.T(m.map, 13, Ui.Text).At(0, 0));
                        var bar = new Grid { Height = 6, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 14, 0) };
                        bar.Children.Add(new Border { Background = new SolidColorBrush(Color.FromArgb(0x26, 255, 255, 255)), CornerRadius = new CornerRadius(3) });
                        var fill = new Border { Background = PlayPage.Rate(m.onTime), CornerRadius = new CornerRadius(3), HorizontalAlignment = HorizontalAlignment.Left };
                        bar.Children.Add(fill);
                        bar.SizeChanged += (o, e) => fill.Width = Math.Max(0, bar.ActualWidth * m.onTime / 100);
                        r.Children.Add(bar.At(0, 1));
                        r.Children.Add(Ui.T(m.onTime.ToString("0.0") + " %", 13, PlayPage.Rate(m.onTime)).At(0, 2));
                        r.Children.Add(Ui.T("p95 " + m.p95.ToString("0.0"), 12, Ui.Dim).At(0, 3));
                        mp.Children.Add(r);
                    }
                    var card = Ui.Card(mp);
                    card.Margin = new Thickness(0, 14, 0, 0);
                    detail.Children.Add(card);
                }
            }
            else detail.Children.Add(Ui.Card(Ui.Para("This game start logged no frame times: VR did not start, or the game closed in the menu. The log may say why (SUPPORT → export a report).", Ui.Text)).M(0, 16, 0, 0));

            var facts = new StackPanel();
            facts.Children.Add(Ui.Label("Setup").M(0, 0, 0, 6));
            void Fact(string k, string v) { if (string.IsNullOrEmpty(v)) return; var r = Ui.Columns("150", "*"); r.Children.Add(Ui.T(k, 12.5, Ui.Dim).At(0, 0)); r.Children.Add(Ui.T(v, 12.5, Ui.Text, wrap: true).At(0, 1)); r.Margin = new Thickness(0, 2, 0, 2); facts.Children.Add(r); }
            Fact("Eye size", s.EyeSize);
            Fact("RenderScale", s.RenderScale);
            Fact("Headset system", s.HeadsetSystem);
            Fact("Offset checks", s.OffsetTotal > 0 ? s.OffsetOk + " / " + s.OffsetTotal + (s.OffsetOk < s.OffsetTotal ? "  (game update? some features turned off)" : " ok") : null);
            Fact("Errors in log", s.Errors > 0 ? s.Errors.ToString() : "none");
            if (s.Crashed) Fact("Crash", "bmvr_crash.txt was written: SUPPORT → export a report and send it.");
            var fc = Ui.Card(facts);
            fc.Margin = new Thickness(0, 14, 0, 12);
            detail.Children.Add(fc);
            Ui.FadeIn(detail, 180, 6);
        }

        private async void Delete(SessionSummary s)
        {
            if (await Win.Dialog("Delete this session?", "Removes the launcher's copy of this game start's log and numbers. The game's own files stay.", "Delete", "Cancel") != 0) return;
            SessionStore.Delete(s);
            picked = null;
            State.ReloadSessions();
        }
    }
}
