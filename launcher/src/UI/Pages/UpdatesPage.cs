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
    /// UPDATES: the GitHub releases of the chosen channel, what is new since the installed release, and the install
    /// (download, check, replace with rollback, and the launcher itself when the release brings a new one).
    /// </summary>
    public sealed class UpdatesPage : PageBase
    {
        private readonly StackPanel content = new StackPanel { MaxWidth = 920, HorizontalAlignment = HorizontalAlignment.Left };
        private readonly Segmented channel = new Segmented(new[] { "Stable", "Stable + betas" });
        private readonly Button checkNow;
        private static bool installing;

        public UpdatesPage(AppState state) : base(state)
        {
            RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            RowDefinitions.Add(new RowDefinition());
            checkNow = MainWindow.DialogButton("Check now", null, false, async () => await State.CheckUpdatesAsync());
            checkNow.Margin = new Thickness(16, 0, 0, 0);
            var tools = Ui.Row(channel, checkNow);
            channel.VerticalAlignment = VerticalAlignment.Center;
            var head = Ui.Stack(new PageHeader("Updates", tools),
                Ui.T("From the project's GitHub releases. Installing keeps your VR settings.", 12.5, Ui.Dim).M(G.P(45), G.P(10), 0, 0));
            channel.Changed += async i => { State.Prefs.IncludeBetas = i == 1; State.Prefs.Save(); await State.CheckUpdatesAsync(); };
            channel.ToolTip = "Betas are test builds (experimental-beta-…): newer features, more rough edges.";
            Children.Add(head.At(0));
            var sv = Ui.Scroll(content);
            sv.Margin = new Thickness(0, 16, 0, 0);
            Children.Add(sv.At(1));
            state.UpdatesChanged += () => { if (IsVisible) Build(); };
            state.ModChanged += () => { if (IsVisible) Build(); };
        }

        public override IEnumerable<FooterHint> Hints => installing
            ? new[] { new FooterHint("Installing · keep the game closed") }
            : new[] { new FooterHint("Your config.txt is never replaced"), new FooterHint("Check now", "F5", async () => await State.CheckUpdatesAsync()) };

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
                if (installed == ModInstall.DevBuild) status.Children.Add(Ui.Para("This is a developer build: it gets no update offers. Install a release below to go back to the releases.", Ui.Dim));
                else if (u.UpdateAvailable)
                {
                    var n = u.Newer[0];
                    status.Children.Add(Ui.T((installed == null ? "Latest: " : "New: ") + n.Tag, 15, Ui.Orange, true).M(0, 0, 0, 2));
                    status.Children.Add(Ui.Para(n.Title + "   ·   " + n.Published.ToLocalTime().ToString("d MMMM yyyy") + (n.Zip != null ? "   ·   " + FileUtil.HumanSize(n.Zip.Size) : ""), Ui.Dim));
                    var row = Ui.Row(MainWindow.DialogButton(installed == null ? "Install " + n.Tag : "Update to " + n.Tag, null, true, () => _ = InstallAsync(State, n)));
                    if (installed != null && n.Tag != State.Prefs.SkippedRelease)
                        row.Children.Add(MainWindow.DialogButton("Skip this version", null, false, () => { State.Prefs.SkippedRelease = n.Tag; State.Prefs.Save(); Win.Toast("You won't be asked about " + n.Tag + " again"); }).M(12, 0, 0, 0));
                    row.Margin = new Thickness(0, 14, 0, 0);
                    status.Children.Add(row);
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
            acts.Children.Add(Ui.Flat(Ui.T("GITHUB", 12, null, true), () => FileUtil.OpenUrl(r.HtmlUrl)));
            if (r.Zip != null && r.Tag != State.InstalledRelease)
                acts.Children.Add(Ui.Flat(Ui.T("INSTALL", 12, Ui.Orange, true), () => _ = InstallAsync(State, r)).Tip("Install this release (also to go back to an older one)."));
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
                var img = Regex.Match(t, @"!\[([^\]]*)\]\(([^)\s]+)\)");
                if (img.Success) { Flush(); var im = Image(img.Groups[2].Value, 220); if (im != null) p.Children.Add(im.M(0, 4, 0, 12)); continue; }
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

        private static TextBlock Rich(string text, double size, Brush fg)
        {
            var tb = new TextBlock { FontSize = size, Foreground = fg, TextWrapping = TextWrapping.Wrap, FontFamily = Ui.Body };
            int pos = 0;
            foreach (Match m in Inline.Matches(text))
            {
                if (m.Index > pos) tb.Inlines.Add(new Run(text.Substring(pos, m.Index - pos)));
                if (m.Groups[1].Success) tb.Inlines.Add(new Run(m.Groups[1].Value) { FontWeight = FontWeights.SemiBold, Foreground = Ui.Text });
                else if (m.Groups[2].Success) tb.Inlines.Add(new Run(m.Groups[2].Value) { FontFamily = new FontFamily("Consolas"), Foreground = Ui.Text });
                else
                {
                    var url = m.Groups[4].Value;
                    var link = new Hyperlink(new Run(m.Groups[3].Value)) { Foreground = Ui.Orange, TextDecorations = null, Cursor = System.Windows.Input.Cursors.Hand };
                    link.ToolTip = url;
                    if (url.StartsWith("https://", StringComparison.OrdinalIgnoreCase)) link.Click += (s, e) => FileUtil.OpenUrl(url);
                    tb.Inlines.Add(link);
                }
                pos = m.Index + m.Length;
            }
            if (pos < text.Length) tb.Inlines.Add(new Run(text.Substring(pos)));
            return tb;
        }

        /// <summary>A release picture (https only), loaded in the background and faded in.</summary>
        public static FrameworkElement Image(string url, double maxHeight)
        {
            if (!url.StartsWith("https://", StringComparison.OrdinalIgnoreCase)) return null;
            try
            {
                var bmp = new BitmapImage();
                bmp.BeginInit();
                bmp.UriSource = new Uri(url);
                bmp.CacheOption = BitmapCacheOption.OnLoad;
                bmp.DecodePixelWidth = 1200;
                bmp.EndInit();
                var img = new Image { Source = bmp, Stretch = Stretch.UniformToFill, MaxHeight = maxHeight, HorizontalAlignment = HorizontalAlignment.Stretch, VerticalAlignment = VerticalAlignment.Center, Opacity = 0 };
                bmp.DownloadCompleted += (s, e) => Ui.FadeIn(img, 300, 0);
                bmp.DownloadFailed += (s, e) => img.Visibility = Visibility.Collapsed;
                if (!bmp.IsDownloading) img.Opacity = 1;
                return new Border { Child = img, ClipToBounds = true, MaxHeight = maxHeight, CornerRadius = new CornerRadius(2) };
            }
            catch (Exception) { return null; }
        }

        // ------------------------------------------------------------------ offer and install

        /// <summary>The prompt at start when a newer release is out: Install now / Skip this version / Later.</summary>
        public static async void OfferAsync(AppState state)
        {
            var u = state.Updates;
            if (u == null || !u.UpdateAvailable || installing) return;
            var n = u.Newer[0];
            var body = new StackPanel();
            var hero = n.Notes.Image != null ? Image(n.Notes.Image, 200) : null;
            if (hero != null) body.Children.Add(hero.M(0, 0, 0, 14));
            body.Children.Add(Ui.T(n.Title, 15, Ui.Text, weight: FontWeights.SemiBold).M(0, 0, 0, 8));
            var hl = Highlights(u.Newer.Take(3).ToList(), 3);
            body.Children.Add(new ScrollViewer { Content = hl, MaxHeight = 260, VerticalScrollBarVisibility = ScrollBarVisibility.Auto });
            body.Children.Add(Ui.T("You have " + (state.InstalledRelease ?? "no release") + ". Your settings are kept. Close the game before installing.", 12, Ui.Faint, wrap: true).M(0, 12, 0, 0));
            int r = await MainWindow.Instance.Dialog("Black Mesa VR " + n.Tag + " is out", body, "Install now", "Skip this version", "Later");
            if (r == 0) await InstallAsync(state, n);
            else if (r == 1) { state.Prefs.SkippedRelease = n.Tag; state.Prefs.Save(); }
        }

        public static async Task InstallAsync(AppState state, Release rel)
        {
            var win = MainWindow.Instance;
            if (installing || rel?.Zip == null) return;
            if (state.Mod == null) { await win.Dialog("Black Mesa not found", "Point the launcher at your Black Mesa folder first (PLAY → Locate bms.exe).", "OK"); return; }
            while (GameProcess.Running(state.Mod.GameDir).Count > 0)
            {
                if (await win.Dialog("Close Black Mesa first", "The mod's files are in use while the game runs. Quit the game, then continue.", "Continue", "Cancel") != 0) return;
            }
            installing = true;
            var cts = new CancellationTokenSource();
            var status = Ui.T("Downloading " + rel.Zip.Name + " (" + FileUtil.HumanSize(rel.Zip.Size) + ")…", 13, Ui.Text);
            var bar = new ProgressBar { Minimum = 0, Maximum = 1, Margin = new Thickness(0, 12, 0, 6) };
            var pct = Ui.T("", 11.5, Ui.Dim);
            var cancel = Ui.Ghost("Cancel", () => cts.Cancel());
            cancel.HorizontalAlignment = HorizontalAlignment.Right;
            cancel.Margin = new Thickness(0, 14, 0, 0);
            win.Busy("Installing " + rel.Tag, Ui.Stack(status, bar, pct, cancel));
            win.SetHint("Installing · keep the game closed");
            try
            {
                var progress = new Progress<double>(v => { bar.Value = v; pct.Text = (v * 100).ToString("0") + " %   ·   " + FileUtil.HumanSize((long)(v * rel.Zip.Size)) + " of " + FileUtil.HumanSize(rel.Zip.Size); });
                var zip = await Updater.DownloadAsync(rel.Zip, progress, cts.Token);
                cancel.IsEnabled = false;
                status.Text = "Checking and unpacking…";
                bar.IsIndeterminate = true;
                var staging = await Task.Run(() => Updater.Stage(zip, rel.Tag));
                bool updateLauncher = true;
                if (Updater.StagedLauncherDiffers(staging, AppPaths.ExePath))
                {
                    win.CloseOverlay();
                    int a = await win.Dialog("New launcher included",
                        "This release also brings a new version of this launcher. Update it too? The launcher restarts by itself afterwards.",
                        "Update the launcher too", "Keep this launcher");
                    updateLauncher = a == 0;
                    win.Busy("Installing " + rel.Tag, Ui.Stack(status, bar));
                }
                status.Text = "Copying files…";
                var gameDir = state.Mod.GameDir;
                var res = await Task.Run(() => Updater.Install(staging, gameDir, AppPaths.ExePath, updateLauncher));
                try { FileUtil.DeleteDirectory(staging); } catch (Exception) { }
                win.CloseOverlay();
                installing = false;
                state.Prefs.SkippedRelease = null;
                state.Prefs.Save();
                state.RefreshMod();

                var summary = $"{res.Added + res.Replaced} files updated, {res.Unchanged} unchanged" + (res.Removed > 0 ? $", {res.Removed} no longer needed set aside" : "") + ". Your VR settings were kept.";
                if (res.LauncherReplaced)
                {
                    await win.Dialog(res.Release + " installed", summary + "\n\nThe launcher restarts now to finish its own update.", "Restart launcher");
                    App.Restart(res.LauncherPath, "updates");
                    return;
                }
                var next = await win.Dialog(res.Release + " installed", summary, "Play", "Close");
                if (next == 0) win.Show("play");
            }
            catch (OperationCanceledException)
            {
                win.CloseOverlay();
                win.Toast("Download cancelled", true);
            }
            catch (Exception e)
            {
                Log.Error("install " + rel.Tag, e);
                win.CloseOverlay();
                await win.Dialog("Install failed", "Nothing was changed: every file was put back.\n\n" + e.Message, "OK");
            }
            finally
            {
                installing = false;
                win.SetHint("Your config.txt is never replaced");
            }
        }
    }
}
