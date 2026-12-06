using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Shapes;
using BMVR.Launcher.Core;

namespace BMVR.Launcher.UI
{
    /// <summary>A small label over a big number (fps, on-time share).</summary>
    public sealed class StatTile : StackPanel
    {
        private readonly TextBlock value, sub;
        public StatTile(string label, double valueSize = 26)
        {
            Margin = new Thickness(0, 0, 30, 0);
            Children.Add(Ui.Caption(label));
            value = Ui.T("–", valueSize, Ui.Text, true, FontWeights.Bold);
            value.Margin = new Thickness(0, 2, 0, 0);
            Children.Add(value);
            sub = Ui.T("", 11.5, Ui.Faint);
            Children.Add(sub);
        }
        public void Set(string v, string subText = null, Brush color = null)
        {
            value.Text = v;
            value.Foreground = color ?? Ui.Text;
            sub.Text = subText ?? "";
        }
    }

    /// <summary>Two or three side-by-side choices (Right / Left).</summary>
    public sealed class Segmented : StackPanel
    {
        private readonly List<RadioButton> buttons = new List<RadioButton>();
        private bool quiet;
        public event Action<int> Changed;

        public Segmented(IEnumerable<string> names)
        {
            Orientation = Orientation.Horizontal;
            string group = "seg" + Guid.NewGuid().ToString("N");
            int i = 0;
            foreach (var n in names)
            {
                int idx = i++;
                var rb = new RadioButton { Content = n.ToUpperInvariant(), GroupName = group, Style = Ui.S("TabButton"), FontSize = 12.5 };
                rb.Checked += (s, e) => { if (!quiet) Changed?.Invoke(idx); };
                buttons.Add(rb);
                Children.Add(rb);
            }
        }

        public int Index
        {
            get => buttons.FindIndex(b => b.IsChecked == true);
            set { quiet = true; for (int i = 0; i < buttons.Count; i++) buttons[i].IsChecked = i == value; quiet = false; }
        }
    }

    /// <summary>Frame-time chart: one bar per 10 s window (on-time share), with p95 as a line against the frame budget.</summary>
    public sealed class FrameChart : FrameworkElement
    {
        private List<PerfWindow> windows = new List<PerfWindow>();
        private int hover = -1;
        public event Action<PerfWindow> Hovered;

        public FrameChart() { Height = 190; ClipToBounds = true; Cursor = Cursors.Cross; }

        public void Set(List<PerfWindow> w) { windows = w ?? new List<PerfWindow>(); hover = -1; InvalidateVisual(); }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            if (windows.Count == 0) return;
            double x = e.GetPosition(this).X - 40;
            double w = ActualWidth - 40;
            int i = (int)Math.Floor(x / w * windows.Count);
            i = Math.Max(0, Math.Min(windows.Count - 1, i));
            if (i != hover) { hover = i; InvalidateVisual(); Hovered?.Invoke(windows[i]); }
        }

        protected override void OnMouseLeave(MouseEventArgs e) { hover = -1; InvalidateVisual(); Hovered?.Invoke(null); }

        protected override void OnRender(DrawingContext dc)
        {
            double W = ActualWidth, H = ActualHeight;
            dc.DrawRectangle(Brushes.Transparent, null, new Rect(0, 0, W, H));
            var grid = new Pen(new SolidColorBrush(Color.FromArgb(0x22, 255, 255, 255)), 1);
            var faint = Ui.Faint;
            double left = 40, top = 8, bottom = H - 18, plotH = bottom - top, plotW = W - left;
            var tf = new Typeface(Ui.Body, FontStyles.Normal, FontWeights.Normal, FontStretches.Normal);
            double dpi = VisualTreeHelper.GetDpi(this).PixelsPerDip;
            void Txt(string s, double x, double y, Brush b, TextAlignment a = TextAlignment.Left)
            {
                var ft = new FormattedText(s, CultureInfo.InvariantCulture, FlowDirection.LeftToRight, tf, 10.5, b, dpi) { TextAlignment = a };
                dc.DrawText(ft, new Point(x, y));
            }
            foreach (var pct in new[] { 0, 50, 100 })
            {
                double y = bottom - plotH * pct / 100.0;
                dc.DrawLine(grid, new Point(left, y), new Point(W, y));
                Txt(pct + " %", left - 6, y - 7, faint, TextAlignment.Right);
            }
            if (windows.Count == 0)
            {
                Txt("No frame-time data in this session (the 10 s summaries start with the first VR frame).", left + 10, top + plotH / 2 - 8, faint);
                return;
            }
            double bw = plotW / windows.Count;
            double budget = windows.Select(w => w.BudgetMs).Where(b => b > 0).DefaultIfEmpty(11.1).Average();
            double maxMs = Math.Max(budget * 2, windows.Select(w => w.P95).DefaultIfEmpty(0).Max() * 1.1);
            var good = Ui.B("Good"); var warn = Ui.B("Warn"); var bad = Ui.B("Bad");
            string lastMap = null;
            for (int i = 0; i < windows.Count; i++)
            {
                var w = windows[i];
                double h = plotH * Math.Max(0, Math.Min(100, w.OnTimePct)) / 100.0;
                var fill = w.OnTimePct >= 95 ? good : w.OnTimePct >= 75 ? warn : bad;
                dc.PushOpacity(i == hover ? 1 : 0.62);
                dc.DrawRectangle(fill, null, new Rect(left + i * bw + (bw > 4 ? 0.5 : 0), bottom - h, Math.Max(1, bw - (bw > 4 ? 1 : 0)), h));
                dc.Pop();
                if (w.Map != lastMap && !string.IsNullOrEmpty(w.Map))
                {
                    lastMap = w.Map;
                    dc.DrawLine(new Pen(Ui.Orange, 1) { DashStyle = DashStyles.Dash }, new Point(left + i * bw, top), new Point(left + i * bw, bottom));
                    Txt(w.Map, left + i * bw + 3, bottom + 2, Ui.Dim);
                }
            }
            // p95 frame time against the budget, scaled to the plot (budget at half height).
            var line = new StreamGeometry();
            using (var c = line.Open())
            {
                for (int i = 0; i < windows.Count; i++)
                {
                    double y = bottom - plotH * Math.Min(1, windows[i].P95 / maxMs);
                    var pt = new Point(left + (i + 0.5) * bw, y);
                    if (i == 0) c.BeginFigure(pt, false, false); else c.LineTo(pt, true, true);
                }
            }
            dc.DrawGeometry(null, new Pen(Brushes.White, 1.4), line);
            double by = bottom - plotH * budget / maxMs;
            dc.DrawLine(new Pen(new SolidColorBrush(Color.FromArgb(0x90, 255, 255, 255)), 1) { DashStyle = DashStyles.Dot }, new Point(left, by), new Point(W, by));
            Txt("budget " + budget.ToString("0.0", CultureInfo.InvariantCulture) + " ms", W - 4, by - 15, Brushes.White, TextAlignment.Right);
            if (hover >= 0) dc.DrawRectangle(null, new Pen(Brushes.White, 1), new Rect(left + hover * bw, top, Math.Max(1, bw), plotH));
        }
    }

    /// <summary>The coloured state dot and words of a check.</summary>
    public static class CheckLook
    {
        public static Brush Color(CheckState s) =>
            s == CheckState.Ok ? Ui.B("Good") : s == CheckState.Warn ? Ui.B("Warn") : s == CheckState.Fail ? Ui.B("Bad") : Ui.B("Teal");
    }
}
