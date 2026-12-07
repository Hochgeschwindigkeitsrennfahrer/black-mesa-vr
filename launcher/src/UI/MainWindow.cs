using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Media.Imaging;
using System.Windows.Shapes;
using System.Windows.Shell;
using System.Windows.Threading;
using BMVR.Launcher.Core;
using BMVR.Launcher.UI.Pages;

namespace BMVR.Launcher.UI
{
    /// <summary>
    /// Borderless window laid out like the game's menu: the logo and an uppercase menu on the left over the Xen backdrop,
    /// the page on the right, and an orange hint bar along the bottom.
    /// </summary>
    public sealed class MainWindow : Window
    {
        private readonly AppState state;
        private readonly Image wallpaper = new Image { Stretch = Stretch.UniformToFill, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        // The next chapter still fades in on top of the current one, then takes its place.
        private readonly Image wallpaperNext = new Image { Stretch = Stretch.UniformToFill, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, Opacity = 0, Visibility = Visibility.Collapsed };
        private bool wallpaperPending;
        private readonly Rectangle skrim = new Rectangle { Fill = new SolidColorBrush(Color.FromRgb(0x2d, 0x2d, 0x2d)), Opacity = 0, IsHitTestVisible = false };
        private readonly Image mark = new Image { HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Bottom, Opacity = 0, IsHitTestVisible = false, Stretch = Stretch.Fill };
        private readonly ContentControl host = new ContentControl { Focusable = false };
        private readonly ContentControl logoHost = new ContentControl { Focusable = false };
        private readonly FooterBar hintBar = new FooterBar();
        private readonly TextBlock footer = Ui.T("", 11.5, Ui.Faint);
        private readonly Dictionary<string, PageBase> pages = new Dictionary<string, PageBase>();
        private readonly Dictionary<string, MenuItem> nav = new Dictionary<string, MenuItem>();
        private readonly MenuList menu = new MenuList();
        private readonly Ellipse updateBadge = new Ellipse { Width = 9, Height = 9, Margin = new Thickness(12, 2, 0, 0), VerticalAlignment = VerticalAlignment.Center, Visibility = Visibility.Collapsed };
        private readonly Grid overlay = new Grid { Visibility = Visibility.Collapsed };
        private readonly StackPanel toasts = new StackPanel { HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Bottom, Margin = new Thickness(0, 0, 24, 90) };
        private PageBase current;
        private bool offeredUpdate;
        private Action<int> overlayButton;

        public static MainWindow Instance { get; private set; }

        public MainWindow(AppState state, string startPage)
        {
            Instance = this;
            this.state = state;
            Ui.Accent(GameUi.BlueShift ? Ui.BlueShiftAccent : Ui.BlackMesaAccent, 0);   // before anything mixes the accent into its colours
            Title = "Black Mesa VR";
            // Tall enough that PLAY (checks + last session) fits without scrolling; never taller than the screen's work area.
            var work = SystemParameters.WorkArea;
            Width = Math.Min(1180, work.Width); Height = Math.Min(790, work.Height); MinWidth = 1000; MinHeight = 640;
            WindowStartupLocation = WindowStartupLocation.CenterScreen;
            WindowStyle = WindowStyle.None;
            ResizeMode = ResizeMode.CanResize;
            Background = new SolidColorBrush(Color.FromRgb(8, 7, 14));
            SetResourceReference(FontFamilyProperty, "Body");
            UseLayoutRounding = true;
            TextOptions.SetTextFormattingMode(this, TextFormattingMode.Ideal);
            try { Icon = BitmapFrame.Create(Assembly.GetExecutingAssembly().GetManifestResourceStream("BMVR.icon.ico")); } catch (Exception) { }   // the VR tag on orange (tools/make_launcher_icon.py)
            WindowChrome.SetWindowChrome(this, new WindowChrome
            {
                CaptionHeight = 44, ResizeBorderThickness = new Thickness(6), GlassFrameThickness = new Thickness(0),
                CornerRadius = new CornerRadius(0), UseAeroCaptionButtons = false,
            });
            updateBadge.Fill = Ui.Orange;

            var root = new Grid();
            RenderOptions.SetBitmapScalingMode(wallpaper, BitmapScalingMode.HighQuality);
            RenderOptions.SetBitmapScalingMode(wallpaperNext, BitmapScalingMode.HighQuality);
            wallpaper.Source = GameUi.Wallpaper;
            root.Children.Add(new Rectangle { Fill = new LinearGradientBrush(Color.FromRgb(0x14, 0x12, 0x2e), Color.FromRgb(0x05, 0x05, 0x0c), 90) });
            root.Children.Add(wallpaper);
            root.Children.Add(wallpaperNext);
            root.Children.Add(Shading());
            root.Children.Add(skrim);
            mark.Width = G.P(750); mark.Height = G.P(738);
            root.Children.Add(mark);

            var layout = new Grid();
            layout.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(345) });
            layout.ColumnDefinitions.Add(new ColumnDefinition());
            layout.AddRow("44");
            layout.AddRow("*");
            layout.AddRow("auto");
            root.Children.Add(layout);

            layout.Children.Add(TitleButtons().At(0, 1));
            layout.Children.Add(BuildMenu().At(0, 0));
            Grid.SetRowSpan((UIElement)layout.Children[1], 2);
            host.Margin = new Thickness(10, 0, 34, 0);
            layout.Children.Add(host.At(1, 1));

            var bottom = new Grid { Height = G.P(61) + G.P(29) + 6 };
            // Versions and who made this, in the corner under the menu, clear of the hint bar.
            var corner = new StackPanel { Margin = new Thickness(30, 0, 0, G.P(29) + 12), VerticalAlignment = VerticalAlignment.Bottom, HorizontalAlignment = HorizontalAlignment.Left };
            corner.Children.Add(footer);
            corner.Children.Add(new TextBlock
            {
                Text = "Unofficial fan mod · not affiliated with or endorsed by Valve or Crowbar Collective · Black Mesa and Half-Life are trademarks of their owners",
                FontSize = 10.5, Foreground = Ui.Faint, Opacity = 0.75, Margin = new Thickness(0, 6, 0, 0), TextWrapping = TextWrapping.Wrap, MaxWidth = 290, HorizontalAlignment = HorizontalAlignment.Left,
                IsHitTestVisible = false,
            });
            bottom.Children.Add(hintBar);
            layout.Children.Add(bottom.At(2, 0, 2));
            layout.Children.Add(corner.At(1, 0));
            Grid.SetRowSpan(corner, 2);

            root.Children.Add(toasts);
            root.Children.Add(overlay);
            Content = root;

            pages["play"] = new PlayPage(state);
            pages["performance"] = new PerformancePage(state);
            pages["settings"] = new SettingsPage(state);
            pages["support"] = new SupportPage(state);
            pages["updates"] = new UpdatesPage(state);

            state.ModChanged += () =>
            {
                UpdateFooter();
                if (!GameUi.Loaded && state.Mod != null) { GameUi.Load(state.Mod.GameDir, state.Sessions); Ui.UseGameFont(); ShowLogo(); wallpaper.Source = GameUi.Wallpaper; }
            };
            // Memory: once start-up has settled (pages built, first checks and update check done), drop its garbage; while
            // minimised or while the game runs, give the rest back to Windows too (the game and VR runtime need it).
            var settle = new DispatcherTimer(DispatcherPriority.ApplicationIdle) { Interval = TimeSpan.FromSeconds(15) };
            settle.Tick += (s, e) => { settle.Stop(); Memory.Collect(); };
            settle.Start();
            // Picture and colours change only where the player sees it: when the launcher comes back to the front (the
            // open page reads the live game first), then fading from what was shown before.
            Activated += (s, e) => ShowChanges("activated");
            Deactivated += (s, e) => away = true;
            // Windows may keep the launcher "active" while the game is in front (Steam starts it, the focus lock stops it taking
            // the foreground), so a click or the mouse coming back count too, as long as the game was in front meanwhile.
            PreviewMouseDown += (s, e) => ShowChanges("click");
            MouseEnter += (s, e) => ShowChanges("mouse");
            StateChanged += (s, e) => { if (WindowState != WindowState.Minimized) ShowChanges("restored"); };
            StateChanged += (s, e) => { if (WindowState == WindowState.Minimized) Dispatcher.BeginInvoke(new Action(Memory.Trim), DispatcherPriority.ApplicationIdle); };
            state.GameRunningChanged += () =>
            {
                if (state.GameRunning) WatchForeground();
                if (!state.GameRunning) return;
                var later = new DispatcherTimer { Interval = TimeSpan.FromSeconds(5) };   // after the minimise and the Steam hand-off
                later.Tick += (s, e) => { later.Stop(); Memory.Trim(); };
                later.Start();
            };
            // A new session (the game just closed) may be in another chapter: show its still.
            state.SessionsChanged += () =>
            {
                if (GameUi.Loaded && GameUi.UpdateWallpaper(state.Mod?.GameDir, state.Sessions, state.Launched)) { wallpaperPending = true; BlendWallpaper(); }
            };
            state.UpdatesChanged += OnUpdates;
            UpdateFooter();

            Show(startPage != null && pages.ContainsKey(startPage) ? startPage : "play");
            Loaded += async (s, e) =>
            {
                if (state.Prefs.CheckOnStart || state.InstalledRelease == null) await state.CheckUpdatesAsync();
            };
            PreviewKeyDown += OnKey;
        }

        /// <summary>
        /// The menu's shading (component-wallpaper.qml): #111 at 35 %, tinted orange towards the left. Pages other than the
        /// main menu add the grey skrim and the Black Mesa mark in the corner.
        /// </summary>
        private static FrameworkElement Shading()
        {
            Color Mix(Color o, double t) => Color.FromArgb(255, (byte)(0x11 + (o.R - 0x11) * t), (byte)(0x11 + (o.G - 0x11) * t), (byte)(0x11 + (o.B - 0x11) * t));
            var fill = new LinearGradientBrush(Mix(Ui.OrangeColor, 0.13 / 0.35), Mix(Ui.OrangeColor, 0), 0);
            Ui.AccentChanged += (c, ms) => Ui.Tint(fill.GradientStops[0], Mix(c, 0.13 / 0.35), ms);   // built once, lives with the window
            return new Rectangle { Opacity = 0.35, IsHitTestVisible = false, Fill = fill };
        }

        private void OnKey(object sender, KeyEventArgs e)
        {
            if (overlay.Visibility == Visibility.Visible)
            {
                if (e.Key == Key.Escape && overlay.Tag is Action cancel) { cancel(); e.Handled = true; }
                else if (e.Key == Key.Enter && overlayButton != null && !(Keyboard.FocusedElement is TextBox tb && tb.AcceptsReturn)) { overlayButton(0); e.Handled = true; }
                return;
            }
            bool typing = Keyboard.FocusedElement is TextBox;
            if (typing && e.Key != Key.Escape) return;
            if (typing) { Keyboard.ClearFocus(); Focus(); e.Handled = true; return; }
            if (current != null && current.OnKey(e.Key)) { e.Handled = true; return; }
            var k = e.Key.ToString().ToUpperInvariant();
            var hint = hintBar.Hints.FirstOrDefault(h => h.Click != null && h.Key != null && KeyName(h.Key) == k);
            if (hint != null) { Sfx.Click(); hint.Click(); e.Handled = true; }
        }

        private static string KeyName(string cap)
        {
            switch (cap.ToUpperInvariant())
            {
                case "ENTER": return "RETURN";
                case "ESC": return "ESCAPE";
                case "DEL": return "DELETE";
                default: return cap.ToUpperInvariant();
            }
        }

        /// <summary>A new chapter still (a session just saved) fades in over the old one, but only where the player sees it:
        /// right away if the launcher is in front, else when it is next activated (it usually waits minimised while the
        /// game runs).</summary>
        /// <summary>A launch: the picture of the last session of that game (the newest of any game until then).</summary>
        public void ShowWallpaperFor(bool blueShift)
        {
            holdForRefocus = true;   // the game takes the front now: the change shows when the player comes back
            away = false;
            WatchForeground();
            if (GameUi.Loaded) GameUi.UpdateWallpaper(state.Mod?.GameDir, state.Sessions, blueShift);
            wallpaperPending = true;   // the colours may change even when the picture does not
        }

        /// <summary>The game is on a new map (the live log): its chapter's picture, blended in now or when the launcher is
        /// next in front.</summary>
        public void ShowWallpaperForMap(string map, bool blueShift)
        {
            var live = new SessionSummary { Game = blueShift ? "Blue Shift" : "Black Mesa" };
            live.Maps.Add(map);
            if (GameUi.Loaded && GameUi.UpdateWallpaper(state.Mod?.GameDir, new[] { live }.Concat(state.Sessions ?? Enumerable.Empty<SessionSummary>()))) wallpaperPending = true;
            BlendWallpaper();
        }

        private bool holdForRefocus;
        /// <summary>Something else had the foreground since the launcher last showed its changes.</summary>
        private bool away;
        private DispatcherTimer foregroundWatch;

        [System.Runtime.InteropServices.DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
        private bool InFront => WindowState != WindowState.Minimized && GetForegroundWindow() == new System.Windows.Interop.WindowInteropHelper(this).Handle;

        /// <summary>While a launch is pending or the game runs: notices when something else has the foreground, even if the
        /// launcher never hears it lost focus. One cheap call a second.</summary>
        private void WatchForeground()
        {
            foregroundWatch?.Stop();
            foregroundWatch = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
            foregroundWatch.Tick += (s, e) =>
            {
                if (!InFront) away = true;
                if (!holdForRefocus && !state.GameRunning) foregroundWatch.Stop();
            };
            foregroundWatch.Start();
        }

        /// <summary>The player is looking at the launcher again: the open page reads the live game, then the picture and
        /// colours fade from what was shown before to the newest.</summary>
        private void ShowChanges(string why)
        {
            if (!away || !InFront) return;   // only on coming back (the mouse events fire often)
            away = false;
            holdForRefocus = false;
            current?.OnWindowActivated();
            if (wallpaperPending) Log.Info("Theme: showing changes (" + why + ")");
            BlendWallpaper(true);
        }

        /// <param name="activation">From Activated. Otherwise only while the launcher is in front and no launch is waiting
        /// for the player to come back.</param>
        private void BlendWallpaper(bool activation = false, bool force = false)
        {
            if (!wallpaperPending || (!force && (!IsActive || WindowState == WindowState.Minimized || (!activation && holdForRefocus)))) return;
            wallpaperPending = false;
            Ui.Accent(GameUi.BlueShift ? Ui.BlueShiftAccent : Ui.BlackMesaAccent, 1400);   // with the picture: Blue Shift blue, Black Mesa orange
            var next = GameUi.Wallpaper;
            if (next == null || ReferenceEquals(next, wallpaper.Source)) return;
            if (wallpaper.Source == null) { wallpaper.Source = next; return; }
            wallpaperNext.BeginAnimation(OpacityProperty, null);
            wallpaperNext.Source = next;
            wallpaperNext.Opacity = 0;
            wallpaperNext.Visibility = Visibility.Visible;
            var fade = new DoubleAnimation(0, 1, TimeSpan.FromMilliseconds(1400)) { EasingFunction = new SineEase { EasingMode = EasingMode.EaseInOut } };
            fade.Completed += (s, e) =>
            {
                if (!ReferenceEquals(wallpaperNext.Source, next)) return;   // another blend took over
                wallpaper.Source = next;
                wallpaperNext.BeginAnimation(OpacityProperty, null);
                wallpaperNext.Opacity = 0;
                wallpaperNext.Visibility = Visibility.Collapsed;
                wallpaperNext.Source = null;
            };
            wallpaperNext.BeginAnimation(OpacityProperty, fade);
        }

        private Button soundButton;

        private void ToggleSounds()
        {
            state.Prefs.MenuSounds = !state.Prefs.MenuSounds;
            state.Prefs.Save();
            Sfx.Enabled = state.Prefs.MenuSounds;
            Sfx.Click();   // nothing when just muted
            RefreshSoundButton();
            if (current == pages["settings"]) current.OnShown();   // its Menu sounds row
        }

        /// <summary>The speaker shows the current state: E767 sound on, E74F muted (Segoe MDL2 Assets).</summary>
        public void RefreshSoundButton()
        {
            if (soundButton == null) return;
            bool on = state.Prefs.MenuSounds;
            ((TextBlock)soundButton.Content).Text = on ? "" : "";
            soundButton.ToolTip = on ? "Menu sounds on (click to mute)" : "Menu sounds muted (click to turn on)";
            soundButton.Opacity = on ? 1 : 0.55;
        }

        private FrameworkElement TitleButtons()
        {
            var row = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Top };
            Button Btn(string glyph, Action a, Style st = null)
            {
                var b = new Button
                {
                    Content = new TextBlock { Text = glyph, FontFamily = new FontFamily("Segoe MDL2 Assets"), FontSize = 10 },
                    Style = st ?? Ui.S("FlatButton"), Width = 46, Height = 32, MinHeight = 0,
                };
                Ui.SetNoSound(b, true);
                WindowChrome.SetIsHitTestVisibleInChrome(b, true);
                b.Click += (s, e) => a();
                return b;
            }
            // Menu sounds on / off: the speaker of Windows' own icon font, as the caption buttons.
            soundButton = Btn("", ToggleSounds);
            soundButton.Margin = new Thickness(0, 0, 8, 0);
            ((TextBlock)soundButton.Content).FontSize = 13;
            RefreshSoundButton();
            row.Children.Add(soundButton);
            row.Children.Add(Btn("\uE921", () => WindowState = WindowState.Minimized));
            row.Children.Add(Btn("\uE922", () => WindowState = WindowState == WindowState.Maximized ? WindowState.Normal : WindowState.Maximized));
            row.Children.Add(Btn("\uE8BB", Close, Ui.S("CloseButton")));
            return row;
        }

        private FrameworkElement BuildMenu()
        {
            var p = new Grid();
            p.AddRow("auto");
            p.AddRow("*");
            // The logo and the VR tag, centred on the page title's orange bar (same top, same height: G.P(85) under the
            // 44 px title row).
            var top = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(30, 44, 0, 0), Height = G.P(85) };
            logoHost.VerticalAlignment = VerticalAlignment.Center;
            top.Children.Add(logoHost);
            ShowLogo();
            // The tag is centred on the letters, not on logo.svg's view box (it has more room below the letters than above).
            var (inkMid, inkH) = LogoInk();
            double tagH = Math.Round(inkH * 1.3);
            top.Children.Add(new Border
            {
                Background = Ui.Orange, Height = tagH, Padding = new Thickness(Math.Round(tagH * 0.24), 0, Math.Round(tagH * 0.24), 0), Margin = new Thickness(12, 0, 0, 0),
                VerticalAlignment = VerticalAlignment.Center, RenderTransform = new TranslateTransform(0, Math.Round(inkMid - LogoHeight / 2)),
                Child = TagLetters("VR", Math.Round(tagH * 0.52)),
            });
            p.Children.Add(top.At(0));

            menu.Margin = new Thickness(26, 0, 0, 0);
            menu.VerticalAlignment = VerticalAlignment.Center;
            void Nav(string id, string text, UIElement extra = null)
            {
                var item = new MenuItem(text, extra);
                nav[id] = item;
                menu.Add(item, () => Show(id));
            }
            Nav("play", "Play");
            Nav("performance", "Performance");
            Nav("settings", "Settings");
            Nav("support", "Support");
            Nav("updates", "Updates", updateBadge);
            menu.Children.Add(new Border { Height = G.P(26) });
            menu.Add(new MenuItem("Quit"), Close);
            p.Children.Add(menu.At(1));
            return p;
        }

        /// <summary>The logo's width: logo.svg is 844 x 103, so 250 px wide is 30 px high, which leaves room for the VR tag in
        /// the 345 px menu column (as far from the page title's bar as the title is).</summary>
        private const double LogoWidth = 250, LogoHeight = LogoWidth * 103 / 844;

        /// <summary>Letters drawn as a filled outline, smoothed like the vector logo beside them (text would be hinted to
        /// the pixel grid and look rougher), sized and centred by their ink: <paramref name="capHeight"/> px tall.</summary>
        private FrameworkElement TagLetters(string text, double capHeight)
        {
            var face = new Typeface(Ui.Head, FontStyles.Normal, FontWeights.Bold, FontStretches.Normal);
            double dip = VisualTreeHelper.GetDpi(this).PixelsPerDip;
            Geometry Shape(double size) => new FormattedText(text, System.Globalization.CultureInfo.InvariantCulture, FlowDirection.LeftToRight, face, size, Brushes.White, dip).BuildGeometry(new Point(0, 0));
            var probe = Shape(100).Bounds;
            var geo = Shape(100 * capHeight / probe.Height);
            var b = geo.Bounds;
            geo.Transform = new TranslateTransform(-b.X, -b.Y);
            geo.Freeze();
            return new System.Windows.Shapes.Path { Data = geo, Fill = Brushes.White, VerticalAlignment = VerticalAlignment.Center, SnapsToDevicePixels = false };
        }

        /// <summary>Middle and height of the logo's letters, in px from the top of the logo as drawn (the paths' bounds, not the
        /// view box). The drawn fallback logo: the whole height.</summary>
        private static (double mid, double height) LogoInk()
        {
            if (GameUi.Logo is DrawingImage di && di.Drawing is DrawingGroup g && g.Children.Count > 1)
            {
                var box = g.Children[0].Bounds;   // the view box (Svg puts it first)
                var ink = Rect.Empty;
                for (int i = 1; i < g.Children.Count; i++) ink.Union(g.Children[i].Bounds);
                double s = LogoWidth / box.Width;
                if (!ink.IsEmpty) return ((ink.Top - box.Top + ink.Height / 2) * s, ink.Height * s);
            }
            return (LogoHeight / 2, LogoHeight * 0.6);
        }

        /// <summary>The game's own logo (logo.svg); plain text when the game files are not there.</summary>
        private void ShowLogo()
        {
            if (GameUi.Logo != null)
            {
                logoHost.Content = new Image { Source = GameUi.Logo, Width = LogoWidth, Stretch = Stretch.Uniform, HorizontalAlignment = HorizontalAlignment.Left };
                return;
            }
            // No game files: plain text, never a drawn copy of the game's logo.
            logoHost.Content = new TextBlock { Text = "BLACK MESA", FontFamily = Ui.Head, FontSize = 30, FontWeight = FontWeights.Bold, Foreground = Ui.Text };
        }

        public void Show(string id)
        {
            if (!pages.TryGetValue(id, out var page)) return;
            if (nav.TryGetValue(id, out var item)) menu.SetCurrent(item);
            if (current == page) return;
            current?.OnHidden();
            current = page;
            host.Content = page;
            page.OnShown();
            ScrollToTop(page);   // pages are kept between visits: open each at its top, not where it was left
            RefreshHints();
            bool main = id == "play";
            G.To(skrim, OpacityProperty, main ? 0 : 0.75, 600);
            if (main || GameUi.Mark == null) G.To(mark, OpacityProperty, 0, 300);
            else
            {
                mark.Source = GameUi.Mark;
                mark.BeginAnimation(OpacityProperty, new DoubleAnimationUsingKeyFrames
                {
                    KeyFrames = { new LinearDoubleKeyFrame(mark.Opacity, KeyTime.FromTimeSpan(TimeSpan.FromMilliseconds(150))), new LinearDoubleKeyFrame(1, KeyTime.FromTimeSpan(TimeSpan.FromMilliseconds(750))) },
                });
            }
            Ui.FadeIn(page, 250, -G.P(30));
        }

        private static void ScrollToTop(DependencyObject d)
        {
            if (d is ScrollViewer sv) sv.ScrollToTop();
            for (int i = 0; i < VisualTreeHelper.GetChildrenCount(d); i++) ScrollToTop(VisualTreeHelper.GetChild(d, i));
        }

        /// <summary>Re-reads the open page's footer hints (after a page changes them).</summary>
        public void RefreshHints()
        {
            var hints = current?.Hints?.ToList() ?? new List<FooterHint>();
            if (current != null && current != pages["play"]) hints.Add(new FooterHint("Back", "ESC", () => Show("play")));
            hintBar.Set(hints);
        }

        /// <summary>Old pages set a plain text hint; kept for them.</summary>
        public void SetHint(string text) => RefreshHints();

        private void UpdateFooter()
        {
            var mod = state.InstalledRelease == null ? "Mod not installed" : "Mod " + state.InstalledRelease;
            footer.Text = mod + "   ·   Launcher " + AppPaths.Release;
        }

        private void OnUpdates()
        {
            updateBadge.Visibility = state.Updates != null && state.Updates.UpdateAvailable ? Visibility.Visible : Visibility.Collapsed;
            if (!offeredUpdate && !state.Checking && state.ShouldOfferUpdate && current != pages["updates"] && overlay.Visibility != Visibility.Visible)
            {
                offeredUpdate = true;
                UpdatesPage.NotifyAsync(state);
            }
        }

        /// <summary>Dev aid (--snap DIR): renders each page to DIR\page.png, then closes. No desktop capture needed.</summary>
        public async System.Threading.Tasks.Task SnapAsync(string dir)
        {
            System.IO.Directory.CreateDirectory(dir);
            await System.Threading.Tasks.Task.Delay(2500);   // update check, images
            foreach (var id in new[] { "play", "performance", "settings", "support", "updates" })
            {
                CloseOverlay();
                Show(id);
                await System.Threading.Tasks.Task.Delay(id == "updates" ? 2500 : 900);
                SaveSnap(System.IO.Path.Combine(dir, id + ".png"));
            }
            Show("performance");   // a second visit rebuilds the session detail (the chart moves to a new card)
            await System.Threading.Tasks.Task.Delay(500);
            if (state.Updates != null && state.Updates.Newer.Count > 0)
            {
                Show("play");
                UpdatesPage.NotifyAsync(state);
                await System.Threading.Tasks.Task.Delay(2500);
                SaveSnap(System.IO.Path.Combine(dir, "offer.png"));
                CloseOverlay();
            }
            Close();
        }

        /// <summary>Dev aid (--showcase DIR): records the pages, a chapter change and the switch to Blue Shift and back as
        /// numbered PNG frames, with frames.txt (file, ms since start) for the README GIF (tools/make_showcase_gif.py).</summary>
        public async System.Threading.Tasks.Task ShowcaseAsync(string dir)
        {
            System.IO.Directory.CreateDirectory(dir);
            await System.Threading.Tasks.Task.Delay(2500);   // update check, images
            var saving = new List<System.Threading.Tasks.Task>();
            var times = new List<string>();
            var clock = System.Diagnostics.Stopwatch.StartNew();
            var timer = new DispatcherTimer(DispatcherPriority.Render) { Interval = TimeSpan.FromMilliseconds(40) };
            timer.Tick += (s, e) =>
            {
                var rtb = GrabWindow();
                var name = times.Count.ToString("D4") + ".png";
                times.Add(name + " " + clock.ElapsedMilliseconds);
                var path = System.IO.Path.Combine(dir, name);
                saving.Add(System.Threading.Tasks.Task.Run(() =>
                {
                    var enc = new PngBitmapEncoder();
                    enc.Frames.Add(BitmapFrame.Create(rtb));
                    using (var fs = System.IO.File.Create(path)) enc.Save(fs);
                }));
            };
            async System.Threading.Tasks.Task Hold(int ms) => await System.Threading.Tasks.Task.Delay(ms);
            void Chapter(string map, bool bs)
            {
                var live = new SessionSummary { Game = bs ? "Blue Shift" : "Black Mesa" };
                live.Maps.Add(map);
                GameUi.UpdateWallpaper(state.Mod?.GameDir, new[] { live }.Concat(state.Sessions ?? Enumerable.Empty<SessionSummary>()), bs);
                wallpaperPending = true;
                BlendWallpaper(force: true);
                pages["play"].OnShown();   // Blue Shift first or second
            }
            CloseOverlay();
            Show("play");
            await Hold(300);
            timer.Start();
            await Hold(2000);
            foreach (var id in new[] { "performance", "settings", "support", "updates" }) { Show(id); await Hold(2200); }
            Show("play"); await Hold(1600);
            Chapter("bm_c2a5a", false); await Hold(3000);    // a newer Black Mesa session: its chapter's picture
            Chapter("bs_c2m0a", true); await Hold(3200);     // Blue Shift: its picture and its blue
            Show("performance"); await Hold(2000);
            Show("play"); await Hold(1600);
            Chapter("bm_c2a1a", false); await Hold(2600);    // back to the first frame, so the GIF loops
            timer.Stop();
            await System.Threading.Tasks.Task.WhenAll(saving);
            System.IO.File.WriteAllLines(System.IO.Path.Combine(dir, "frames.txt"), times);
            Close();
        }

        [System.Runtime.InteropServices.DllImport("user32.dll")] private static extern bool PrintWindow(IntPtr hwnd, IntPtr hdc, uint flags);
        [System.Runtime.InteropServices.DllImport("user32.dll")] private static extern IntPtr GetDC(IntPtr hwnd);
        [System.Runtime.InteropServices.DllImport("user32.dll")] private static extern int ReleaseDC(IntPtr hwnd, IntPtr hdc);
        [System.Runtime.InteropServices.DllImport("gdi32.dll")] private static extern IntPtr CreateCompatibleDC(IntPtr hdc);
        [System.Runtime.InteropServices.DllImport("gdi32.dll")] private static extern IntPtr CreateCompatibleBitmap(IntPtr hdc, int w, int h);
        [System.Runtime.InteropServices.DllImport("gdi32.dll")] private static extern IntPtr SelectObject(IntPtr hdc, IntPtr obj);
        [System.Runtime.InteropServices.DllImport("gdi32.dll")] private static extern bool DeleteObject(IntPtr obj);
        [System.Runtime.InteropServices.DllImport("gdi32.dll")] private static extern bool DeleteDC(IntPtr hdc);

        /// <summary>The window as the compositor shows it (PrintWindow, PW_RENDERFULLCONTENT): a few ms, where
        /// RenderTargetBitmap renders everything again in software (~80 ms). Falls back to that.</summary>
        private BitmapSource GrabWindow()
        {
            var dpi = VisualTreeHelper.GetDpi(this);
            var root = (FrameworkElement)Content;
            int w = (int)(root.ActualWidth * dpi.DpiScaleX), h = (int)(root.ActualHeight * dpi.DpiScaleY);
            var hwnd = new System.Windows.Interop.WindowInteropHelper(this).Handle;
            IntPtr screen = GetDC(IntPtr.Zero), dc = CreateCompatibleDC(screen), bmp = CreateCompatibleBitmap(screen, w, h);
            try
            {
                var old = SelectObject(dc, bmp);
                bool ok = PrintWindow(hwnd, dc, 2);
                SelectObject(dc, old);
                if (ok)
                {
                    var src = System.Windows.Interop.Imaging.CreateBitmapSourceFromHBitmap(bmp, IntPtr.Zero, Int32Rect.Empty, BitmapSizeOptions.FromEmptyOptions());
                    src.Freeze();
                    return src;
                }
            }
            finally { DeleteObject(bmp); DeleteDC(dc); ReleaseDC(IntPtr.Zero, screen); }
            var rtb = new RenderTargetBitmap(w, h, 96 * dpi.DpiScaleX, 96 * dpi.DpiScaleY, PixelFormats.Pbgra32);
            rtb.Render(root);
            rtb.Freeze();
            return rtb;
        }

        private void SaveSnap(string path)
        {
            var root = (FrameworkElement)Content;
            var dpi = VisualTreeHelper.GetDpi(this);
            var rtb = new RenderTargetBitmap((int)(root.ActualWidth * dpi.DpiScaleX), (int)(root.ActualHeight * dpi.DpiScaleY), 96 * dpi.DpiScaleX, 96 * dpi.DpiScaleY, PixelFormats.Pbgra32);
            rtb.Render(root);
            var enc = new PngBitmapEncoder();
            enc.Frames.Add(BitmapFrame.Create(rtb));
            using (var fs = System.IO.File.Create(path)) enc.Save(fs);
        }

        public void BringToFront()
        {
            if (WindowState == WindowState.Minimized) WindowState = WindowState.Normal;
            Activate();
            Topmost = true; Topmost = false;
            Focus();
        }

        // ------------------------------------------------------------------ dialogs and toasts (component-alert.qml)

        /// <summary>
        /// A modal over the window. Returns the index of the button pressed (Escape = the last button, Enter = the first).
        /// The first button is the orange one.
        /// </summary>
        public System.Threading.Tasks.Task<int> Dialog(string title, object body, params string[] buttons)
        {
            var tcs = new System.Threading.Tasks.TaskCompletionSource<int>();
            Action<int> done = i => { CloseOverlay(); tcs.TrySetResult(i); };
            var card = BuildDialog(title, body, buttons, done);
            overlay.Tag = (Action)(() => done(buttons.Length - 1));
            OpenOverlay(card);
            overlayButton = buttons.Length > 0 ? done : null;
            return tcs.Task;
        }

        /// <summary>A modal with no buttons (progress); close it with <see cref="CloseOverlay"/>.</summary>
        public void Busy(string title, UIElement body)
        {
            OpenOverlay(BuildDialog(title, body, new string[0], null));
            overlay.Tag = null;
            overlayButton = null;
        }

        private FrameworkElement BuildDialog(string title, object body, string[] buttons, Action<int> done)
        {
            var p = new StackPanel();
            var head = Ui.Columns("auto", "*");
            head.Children.Add(new Rectangle { Width = G.P(8), Height = G.P(52), Fill = Ui.Orange }.At(0, 0));
            var t = G.Bold(title, G.P(34), Ui.Orange);
            t.TextWrapping = TextWrapping.Wrap;
            t.Margin = new Thickness(G.P(24), 0, 0, 0);
            head.Children.Add(t.At(0, 1));
            p.Children.Add(head);
            if (body is string s) p.Children.Add(new TextBlock { Text = s, FontSize = G.P(22) * 0.92, Foreground = Brushes.White, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, G.P(28), 0, 0) });
            else if (body is FrameworkElement u) { u.Margin = new Thickness(u.Margin.Left, u.Margin.Top + G.P(28), u.Margin.Right, u.Margin.Bottom); p.Children.Add(u); }
            if (buttons.Length > 0)
            {
                var row = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, G.P(28), 0, 0) };
                for (int i = 0; i < buttons.Length; i++)
                {
                    int idx = i;
                    string key = i == 0 ? "ENTER" : i == buttons.Length - 1 && buttons.Length > 1 ? "ESC" : null;
                    var b = DialogButton(buttons[i], key, i == 0, () => done(idx));
                    b.Margin = new Thickness(G.P(12), 0, 0, 4);
                    row.Children.Add(b);
                }
                p.Children.Add(row);
            }
            return new Border
            {
                Background = new SolidColorBrush(Color.FromArgb(0xF2, 0x22, 0x22, 0x22)),
                Padding = new Thickness(G.P(40)), Width = G.P(780) + 40, MaxWidth = 720,
                HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center,
                Child = p,
            };
        }

        /// <summary>A dialog button (button-dialog.qml): the key it answers to, then the label.</summary>
        public static Button DialogButton(string text, string key, bool primary, Action click)
        {
            var content = new StackPanel { Orientation = Orientation.Horizontal };
            if (key != null) content.Children.Add(new KeyCap(key, G.P(30)) { Margin = new Thickness(0, 0, G.P(10), 0) });
            content.Children.Add(G.Bold(text, G.P(19), Brushes.White));
            var b = new Button { Content = content, Style = Ui.S(primary ? "PrimaryButton" : "GhostButton"), Height = G.P(52), Padding = new Thickness(G.P(18), 0, G.P(18), 0) };
            if (click != null) b.Click += (s, e) => click();
            return b;
        }

        private void OpenOverlay(FrameworkElement card)
        {
            overlay.Children.Clear();
            var sk = new Border { Background = new SolidColorBrush(Color.FromRgb(0x2d, 0x2d, 0x2d)), Opacity = 0 };
            overlay.Children.Add(sk);
            overlay.Children.Add(card);
            overlay.Visibility = Visibility.Visible;
            G.To(sk, OpacityProperty, 0.9, 250);
            Ui.FadeIn(card, 250, G.P(40));
        }

        public void CloseOverlay()
        {
            overlay.Visibility = Visibility.Collapsed;
            overlay.Children.Clear();
            overlay.Tag = null;
            overlayButton = null;
        }

        public bool OverlayOpen => overlay.Visibility == Visibility.Visible;

        /// <summary>A short note at the bottom right that fades away.</summary>
        public void Toast(string text, bool warn = false)
        {
            var b = new Border
            {
                Background = new SolidColorBrush(Color.FromArgb(0xF2, 0x22, 0x22, 0x22)),
                BorderBrush = warn ? Ui.B("Warn") : Ui.Orange, BorderThickness = new Thickness(G.P(8), 0, 0, 0),
                Padding = new Thickness(14, 10, 18, 10), Margin = new Thickness(0, 6, 0, 0),
                Child = G.Bold(text, 13, Brushes.White),
            };
            toasts.Children.Add(b);
            Ui.FadeIn(b, 180, 10);
            var timer = new System.Windows.Threading.DispatcherTimer { Interval = TimeSpan.FromSeconds(warn ? 6 : 3) };
            timer.Tick += (s, e) => { timer.Stop(); toasts.Children.Remove(b); };
            timer.Start();
        }
    }

    /// <summary>A page of the launcher.</summary>
    public abstract class PageBase : Grid
    {
        protected readonly AppState State;
        protected PageBase(AppState state) { State = state; }
        /// <summary>A plain note for the footer bar.</summary>
        public virtual string Hint => null;
        /// <summary>The footer bar's hints (actions with their keys). Default: the note.</summary>
        public virtual IEnumerable<FooterHint> Hints => Hint == null ? Enumerable.Empty<FooterHint>() : new[] { new FooterHint(Hint) };
        public virtual void OnShown() { }
        public virtual void OnHidden() { }
        /// <summary>The launcher came back to the front.</summary>
        public virtual void OnWindowActivated() { }
        /// <summary>A key pressed while no text box has the focus; true when the page used it.</summary>
        public virtual bool OnKey(Key k) => false;
        protected static MainWindow Win => MainWindow.Instance;
    }
}
