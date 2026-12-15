using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using BMVR.Launcher.Core;

namespace BMVR.Launcher.UI.Pages
{
    /// <summary>
    /// UPDATES: the GitHub releases of the chosen channel and what is new since the installed release. It only tells:
    /// the player downloads and installs a release from its GitHub page (ReleaseFeed: nothing is downloaded or run).
    /// </summary>
    public sealed class UpdatesPage : PageBase
    {
        private readonly StackPanel content = new StackPanel { MaxWidth = 920, HorizontalAlignment = HorizontalAlignment.Left };
        private readonly Segmented channel = new Segmented(new[] { "Stable", "Stable + betas" });
        private readonly Button checkNow;

        public UpdatesPage(AppState state) : base(state)
        {
            RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            RowDefinitions.Add(new RowDefinition());
            checkNow = MainWindow.DialogButton("Check now", null, false, async () => await State.CheckUpdatesAsync());
            checkNow.Margin = new Thickness(16, 0, 0, 0);
            var tools = Ui.Row(channel, checkNow);
            channel.VerticalAlignment = VerticalAlignment.Center;
            var head = Ui.Stack(new PageHeader("Updates", tools),
                Ui.T("From the project's GitHub releases. The launcher only tells you about them: you download and install a release yourself.", 12.5, Ui.Dim).M(G.P(45), G.P(10), 0, 0));
            channel.Changed += async i => { State.Prefs.IncludeBetas = i == 1; State.Prefs.Save(); await State.CheckUpdatesAsync(); };
            channel.ToolTip = "Betas are test builds (experimental-beta-…): newer features, more rough edges.";
            Children.Add(head.At(0));
            var sv = Ui.Scroll(content);
            sv.Margin = new Thickness(0, 16, 0, 0);
            Ui.FastWheel(sv, 160);   // long release notes: WPF's 48 px a notch is a crawl
            Children.Add(sv.At(1));
            state.UpdatesChanged += () => { if (IsVisible) Build(); };
            state.ModChanged += () => { if (IsVisible) Build(); };
        }

        public override IEnumerable<FooterHint> Hints => new[]
        {
            new FooterHint("Releases on GitHub", "F3", () => FileUtil.OpenUrl(ReleaseFeed.PageUrl)),
            new FooterHint("Check now", "F5", async () => await State.CheckUpdatesAsync()),
        };

        public override void OnShown()
        {
            channel.Index = State.Prefs.IncludeBetas ? 1 : 0;
            Build();
            if (State.Updates == null && !State.Checking) _ = State.CheckUpdatesAsync();
        }

        private void Build()
        {
            content.Children.Clear();
            checkNow.IsEnabled = !State.Checking;
            var u = State.Updates;
            var installed = State.InstalledRelease;

            var status = new StackPanel();
            status.Children.Add(Ui.Label("Installed"));
            status.Children.Add(G.Bold(installed ?? "Not installed", G.P(30), installed == null ? Ui.B("Warn") : Ui.Text).M(0, 4, 0, 8));
            if (State.Checking) status.Children.Add(Ui.Para("Looking for new releases…", Ui.Dim));
            else if (u == null) status.Children.Add(Ui.Para("Not checked yet.", Ui.Dim));
            else
            {
                if (u.Error != null) status.Children.Add(Ui.Para("Could not reach GitHub" + (u.All.Count > 0 ? " (showing the list from the last check)" : "") + ": " + u.Error, Ui.B("Warn")).M(0, 0, 0, 8));
                else if (u.FromCache) { }
                if (installed == ModInstall.DevBuild) status.Children.Add(Ui.Para("This is a developer build: it gets no update notices. Download a release from GitHub to go back to the releases.", Ui.Dim));
                else if (u.UpdateAvailable)
                {
                    var n = u.Newer[0];
                    status.Children.Add(Ui.T((installed == null ? "Latest: " : "New: ") + n.Tag, 15, Ui.Orange, true).M(0, 0, 0, 2));
                    status.Children.Add(Ui.Para(n.Title + "   ·   " + n.Published.ToLocalTime().ToString("d MMMM yyyy") + (n.Zip != null ? "   ·   " + FileUtil.HumanSize(n.Zip.Size) : ""), Ui.Dim));
                    var row = Ui.Row(MainWindow.DialogButton("Open release page", null, true, () => FileUtil.OpenUrl(n.PageUrl)));
                    if (installed != null && n.Tag != State.Prefs.SkippedRelease)
                        row.Children.Add(MainWindow.DialogButton("Don't remind me", null, false, () => { State.Prefs.SkippedRelease = n.Tag; State.Prefs.Save(); Win.Toast("You won't be reminded about " + n.Tag + " again"); }).M(12, 0, 0, 0));
                    row.Margin = new Thickness(0, 14, 0, 0);
                    status.Children.Add(row);
                    status.Children.Add(Ui.Para(HowToInstall(n), Ui.Dim).M(0, 12, 0, 0));
                }
                else if (installed != null && u.All.Count > 0) status.Children.Add(Ui.T("✓  Up to date", 14, Ui.B("Good"), true));
            }
            content.Children.Add(Ui.Card(status));

            if (u != null && u.UpdateAvailable && installed != null && installed != ModInstall.DevBuild)
            {
                var wn = new StackPanel();
                wn.Children.Add(Ui.Label(u.Newer.Count == 1 ? "What's new" : "What's new since " + installed + " (" + u.Newer.Count + " releases)").M(0, 0, 0, 10));
                wn.Children.Add(Highlights(u.Newer, 5));
                var c = Ui.Card(wn);
                c.Margin = new Thickness(0, 14, 0, 0);
                content.Children.Add(c);
            }

            if (u != null && u.All.Count > 0)
            {
                content.Children.Add(Ui.Label("All releases").M(2, 22, 0, 8));
                bool first = true;
                foreach (var r in u.All.Take(12))
                {
                    content.Children.Add(ReleaseCard(r, first));
                    first = false;
                }
                var more = Ui.Flat(Ui.T("OLDER RELEASES ON GITHUB ›", 12, null, true), () => FileUtil.OpenUrl(ReleaseFeed.PageUrl));
                more.HorizontalAlignment = HorizontalAlignment.Left;
                more.Margin = new Thickness(0, 4, 0, 20);
                content.Children.Add(more);
            }
        }

        private FrameworkElement ReleaseCard(Release r, bool expanded)
        {
            var p = new StackPanel();
            var head = Ui.Columns("*", "auto");
            var title = Ui.Stack(
                Ui.Row(G.Bold(r.Tag, G.P(22), Ui.Text), r.Prerelease ? Tag("BETA", Ui.B("Teal")) : null, r.Tag == State.InstalledRelease ? Tag("INSTALLED", Ui.B("Good")) : null),
                Ui.T(r.Title + "   ·   " + r.Published.ToLocalTime().ToString("d MMM yyyy"), 12, Ui.Dim, wrap: true).M(0, 2, 0, 0));
            head.Children.Add(title.At(0, 0));
            var acts = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Top };
            var notesHost = new StackPanel();
            var toggle = Ui.Flat(Ui.T(expanded ? "HIDE NOTES" : "NOTES", 12, null, true), null);
            toggle.Click += (s, e) =>
            {
                bool open = notesHost.Children.Count == 0;
                notesHost.Children.Clear();
                if (open) { notesHost.Children.Add(Markdown(r.Body).M(0, 12, 0, 0)); Ui.FadeIn(notesHost, 180, 6); }
                ((TextBlock)toggle.Content).Text = open ? "HIDE NOTES" : "NOTES";
            };
            acts.Children.Add(toggle);
            acts.Children.Add(Ui.Flat(Ui.T("GITHUB", 12, null, true), () => FileUtil.OpenUrl(r.PageUrl)).Tip("The release page, with its zip."));
            head.Children.Add(acts.At(0, 1));
            p.Children.Add(head);
            if (expanded) notesHost.Children.Add(Markdown(r.Body).M(0, 12, 0, 0));
            p.Children.Add(notesHost);
            var card = Ui.Card(p, new Thickness(18, 14, 14, 14));
            card.Margin = new Thickness(0, 0, 0, 10);
            return card;
        }

        private static FrameworkElement Tag(string text, Brush color) => new Border
        {
            BorderBrush = color, BorderThickness = new Thickness(1), Padding = new Thickness(6, 0, 6, 0), Margin = new Thickness(10, 2, 0, 0),
            VerticalAlignment = VerticalAlignment.Center, Child = Ui.T(text, 10.5, color, true),
        };

        private static readonly Regex Boring = new Regex("install|feedback|known issue|download", RegexOptions.IgnoreCase);

        /// <summary>The bold leads of the notes' sections (no install steps, feedback asks or known issues), newest release first.</summary>
        public static FrameworkElement Highlights(List<Release> releases, int perSection)
        {
            var p = new StackPanel();
            bool multi = releases.Count > 1;
            foreach (var r in releases.Take(4))
            {
                var n = r.Notes;
                if (multi) p.Children.Add(Ui.T(r.Tag + "  ·  " + r.Title, 13.5, Ui.Orange, true).M(0, p.Children.Count == 0 ? 0 : 14, 0, 4));
                else if (!string.IsNullOrEmpty(n.Intro)) p.Children.Add(Ui.Para(Trim(n.Intro, 420), Ui.Text, 13.5).M(0, 0, 0, 8));
                foreach (var sec in n.Sections.Where(s => !Boring.IsMatch(s.Key) && s.Value.Count > 0).Take(multi ? 3 : 6))
                {
                    p.Children.Add(Ui.T(sec.Key, 12, Ui.Dim, true).M(0, 6, 0, 2));
                    foreach (var lead in sec.Value.Take(perSection))
                    {
                        var g = Ui.Columns("16", "*");
                        g.Children.Add(new Border { Width = 5, Height = 5, Background = Ui.Orange, VerticalAlignment = VerticalAlignment.Top, Margin = new Thickness(1, 7, 0, 0) }.At(0, 0));
                        g.Children.Add(Ui.T(lead, 13, Ui.Text, wrap: true).At(0, 1));
                        g.Margin = new Thickness(0, 1, 0, 1);
                        p.Children.Add(g);
                    }
                }
            }
            if (releases.Count > 4) p.Children.Add(Ui.Para("…and " + (releases.Count - 4) + " older releases.", Ui.Dim).M(0, 10, 0, 0));
            return p;
        }

        private static string Trim(string s, int max) => s.Length <= max ? s : s.Substring(0, s.LastIndexOf(' ', max)) + " …";

        // ------------------------------------------------------------------ release notes (GitHub markdown, the parts the notes use)

        private static readonly Regex Inline = new Regex(@"\*\*(.+?)\*\*|`([^`]+)`|\[([^\]]+)\]\(([^)\s]+)\)");

        public static FrameworkElement Markdown(string md)
        {
            var p = new StackPanel();
            if (string.IsNullOrEmpty(md)) return p;
            var para = new List<string>();
            void Flush()
            {
                if (para.Count == 0) return;
                p.Children.Add(Rich(string.Join(" ", para), 13, Ui.Text).M(0, 0, 0, 8));
                para.Clear();
            }
            foreach (var raw in md.Replace("\r", "").Split('\n'))
            {
                var line = raw.TrimEnd();
                var t = line.Trim();
                if (t.Length == 0) { Flush(); continue; }
                if (NoteImages.IsPictureLine(t, out var picUrl)) { Flush(); if (picUrl != null) p.Children.Add(Picture(picUrl)); continue; }
                if (t.StartsWith("#")) { Flush(); p.Children.Add(Ui.T(t.TrimStart('#').Trim(), t.StartsWith("###") ? 13 : 15, Ui.Orange, true).M(0, 10, 0, 6)); continue; }
                if (t.StartsWith("- ") || t.StartsWith("* "))
                {
                    Flush();
                    int indent = line.Length - line.TrimStart().Length;
                    var g = Ui.Columns("16", "*");
                    g.Margin = new Thickness(indent * 6, 1, 0, 3);
                    g.Children.Add(new Border { Width = 5, Height = 5, Background = indent > 0 ? Ui.Dim : Ui.Orange, VerticalAlignment = VerticalAlignment.Top, Margin = new Thickness(1, 7, 0, 0) }.At(0, 0));
                    g.Children.Add(Rich(t.Substring(2), 13, Ui.Dim).At(0, 1));
                    p.Children.Add(g);
                    continue;
                }
                if (t.StartsWith("```")) continue;
                para.Add(t);
            }
            Flush();
            return p;
        }

        /// <summary>A notes picture from GitHub (NoteImages): nothing until it has loaded, nothing if it cannot.</summary>
        private static FrameworkElement Picture(string url)
        {
            var img = new Image { Stretch = Stretch.Uniform, HorizontalAlignment = HorizontalAlignment.Left, Margin = new Thickness(0, 4, 0, 12), Visibility = Visibility.Collapsed };
            RenderOptions.SetBitmapScalingMode(img, BitmapScalingMode.HighQuality);
            Show();
            async void Show()
            {
                var src = await NoteImages.LoadAsync(url);
                if (src == null) return;
                img.Source = src;
                img.MaxWidth = ((BitmapSource)src).PixelWidth / VisualTreeHelper.GetDpi(img).PixelsPerDip;
                img.Visibility = Visibility.Visible;
                Ui.FadeIn(img, 180, 0);
            }
            return img;
        }

        private static TextBlock Rich(string text, double size, Brush fg)
        {
            var tb = new TextBlock { FontSize = size, Foreground = fg, TextWrapping = TextWrapping.Wrap, FontFamily = Ui.Body };
            int pos = 0;
            foreach (Match m in Inline.Matches(text))
            {
                if (m.Index > pos) tb.Inlines.Add(new Run(text.Substring(pos, m.Index - pos)));
                if (m.Groups[1].Success) tb.Inlines.Add(new Run(m.Groups[1].Value) { FontWeight = FontWeights.SemiBold, Foreground = Ui.Text });
                else if (m.Groups[2].Success) tb.Inlines.Add(new Run(m.Groups[2].Value) { FontFamily = new FontFamily("Consolas"), Foreground = Ui.Text });
                else tb.Inlines.Add(new Run(m.Groups[3].Value) { Foreground = Ui.Text });   // a link's text only: notes open nothing
                pos = m.Index + m.Length;
            }
            if (pos < text.Length) tb.Inlines.Add(new Run(text.Substring(pos)));
            return tb;
        }

        // ------------------------------------------------------------------ the notice

        /// <summary>What the player does with a release: the launcher installs nothing.</summary>
        public static string HowToInstall(Release r) =>
            "To install: on the release page, download " + (r.Zip?.Name ?? "the release zip") + ", close the game, and copy what is in its "
            + "drop-into-Black-Mesa-folder folder into your Black Mesa folder (replace the files). Your VR settings are kept: the zip has no config.txt.";

        /// <summary>The notice at start when a newer release is out: Open release page / Don't remind me / Later.</summary>
        public static async void NotifyAsync(AppState state)
        {
            var u = state.Updates;
            if (u == null || !u.UpdateAvailable) return;
            var n = u.Newer[0];
            var body = new StackPanel();
            body.Children.Add(Ui.T(n.Title, 15, Ui.Text, weight: FontWeights.SemiBold).M(0, 0, 0, 8));
            var hl = Highlights(u.Newer.Take(3).ToList(), 3);
            body.Children.Add(new ScrollViewer { Content = hl, MaxHeight = 260, VerticalScrollBarVisibility = ScrollBarVisibility.Auto });
            body.Children.Add(Ui.T("You have " + (state.InstalledRelease ?? "no release") + ". " + HowToInstall(n), 12, Ui.Faint, wrap: true).M(0, 12, 0, 0));
            int r = await MainWindow.Instance.Dialog("Black Mesa VR " + n.Tag + " is out", body, "Open release page", "Don't remind me", "Later");
            if (r == 0) FileUtil.OpenUrl(n.PageUrl);
            else if (r == 1) { state.Prefs.SkippedRelease = n.Tag; state.Prefs.Save(); }
        }
    }
}
