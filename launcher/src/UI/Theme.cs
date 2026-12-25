using System;
using System.IO;
using System.Reflection;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Markup;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Shapes;

namespace BMVR.Launcher.UI
{
    /// <summary>Theme resources (Theme.xaml) and small builders so the pages read like layout, not plumbing.</summary>
    public static class Ui
    {
        public static ResourceDictionary Resources { get; private set; }
        /// <summary>The accent for code (Ui.Orange): a brush of its own, outside every resource dictionary (WPF freezes
        /// dictionary brushes once styles use them), so it can fade.</summary>
        private static SolidColorBrush codeAccent;

        public static void Load(Application app)
        {
            using (var s = Assembly.GetExecutingAssembly().GetManifestResourceStream("BMVR.Theme.xaml"))
                Resources = (ResourceDictionary)XamlReader.Load(s);
            codeAccent = new SolidColorBrush(((SolidColorBrush)Resources["Orange"]).Color);
            app.Resources.MergedDictionaries.Add(Resources);
            UseGameFont();
            // The menu's sounds on every button: hover and click (the game's own controls call Sfx themselves).
            EventManager.RegisterClassHandler(typeof(ButtonBase), UIElement.MouseEnterEvent, new System.Windows.Input.MouseEventHandler((s, e) =>
            {
                if (s is ButtonBase b && b.IsEnabled && !GetNoSound(b)) Sfx.Focus();
            }));
            EventManager.RegisterClassHandler(typeof(ButtonBase), ButtonBase.ClickEvent, new RoutedEventHandler((s, e) =>
            {
                if (ReferenceEquals(s, e.OriginalSource) && s is ButtonBase b && !GetNoSound(b)) Sfx.Click();
            }));
        }

        /// <summary>The game's Noto Sans for all text once it is loaded (the styles take the fonts as dynamic resources).</summary>
        public static void UseGameFont()
        {
            if (GameUi.Font == null) return;
            Resources["Head"] = GameUi.Font;
            Resources["Body"] = GameUi.Font;
        }

        public static readonly DependencyProperty NoSoundProperty = DependencyProperty.RegisterAttached("NoSound", typeof(bool), typeof(Ui), new PropertyMetadata(false));
        public static bool GetNoSound(DependencyObject o) => (bool)o.GetValue(NoSoundProperty);
        public static void SetNoSound(DependencyObject o, bool v) => o.SetValue(NoSoundProperty, v);

        public static Brush B(string key) => (Brush)Resources[key];
        public static Style S(string key) => (Style)Resources[key];
        public static FontFamily Head => (FontFamily)Resources["Head"];
        public static FontFamily Body => (FontFamily)Resources["Body"];
        public static Brush Orange => codeAccent;
        public static Brush Text => B("Text");
        public static Brush Dim => B("TextDim");
        public static Brush Faint => B("TextFaint");
        public static Color OrangeColor => (Color)Resources["OrangeColor"];

        /// <summary>The menus' accents: Black Mesa's orange (Theme.xaml), and Blue Shift's from its menu theme
        /// (bshift_misc_dir.vpk ui/themes/default.json, "accent": "#1884e5").</summary>
        public static readonly Color BlackMesaAccent = Color.FromRgb(0xE4, 0x71, 0x25), BlueShiftAccent = Color.FromRgb(0x18, 0x84, 0xE5);
        /// <summary>Raised after the accent changes, with the fade time: for the few gradients and effects that mix the
        /// accent into their own colours. Everything else uses the shared brushes, which fade by themselves.</summary>
        public static event Action<Color, double> AccentChanged;

        /// <summary>Fades the accent of the whole window, with no rebuild and no layout. The styles' brushes (dynamic
        /// resources) are frozen by WPF, so they are swapped for new ones about 30 times a second during the fade; the
        /// brushes code holds (Ui.Orange, the logo's lambda, the gradients) animate their colour.</summary>
        public static void Accent(Color c, double ms)
        {
            if (Resources == null || c == OrangeColor) return;
            var from = OrangeColor;
            Resources["OrangeColor"] = c;
            Tint(codeAccent, c, ms);
            Tint(GameUi.LogoAccent, c, ms);
            AccentChanged?.Invoke(c, ms);

            if (fade != null) { System.Windows.Media.CompositionTarget.Rendering -= fade; fade = null; }
            if (ms <= 0) { SetStyleAccent(c); return; }
            var clock = System.Diagnostics.Stopwatch.StartNew();
            long last = -1000;
            fade = (s, e) =>
            {
                long now = clock.ElapsedMilliseconds;
                double t = Math.Min(1, now / ms);
                if (t < 1 && now - last < 33) return;
                last = now;
                double k = (1 - Math.Cos(t * Math.PI)) / 2;   // sine in-out, as the picture's blend
                // Blended as ColorAnimation blends (linear light), so the styles and the animated brushes match mid-fade.
                SetStyleAccent(Color.FromScRgb(1, (float)(from.ScR + (c.ScR - from.ScR) * k), (float)(from.ScG + (c.ScG - from.ScG) * k), (float)(from.ScB + (c.ScB - from.ScB) * k)));
                if (t >= 1) { System.Windows.Media.CompositionTarget.Rendering -= fade; fade = null; }
            };
            System.Windows.Media.CompositionTarget.Rendering += fade;
        }

        private static EventHandler fade;

        private static void SetStyleAccent(Color c)
        {
            var hot = Color.FromRgb((byte)(c.R + (255 - c.R) * 0.2), (byte)(c.G + (255 - c.G) * 0.2), (byte)(c.B + (255 - c.B) * 0.2));
            Brush Frozen(Color x, byte a) { var b = new SolidColorBrush(Color.FromArgb(a, x.R, x.G, x.B)); b.Freeze(); return b; }
            Resources["Orange"] = Frozen(c, 255);
            Resources["OrangeHot"] = Frozen(hot, 255);
            Resources["OrangeDim"] = Frozen(c, 0x33);
            Resources["OrangeFaint"] = Frozen(c, 0x26);
        }

        /// <summary>Fades a brush code owns to a colour. A frozen one (a style or resource took it) is left as it is
        /// rather than failing.</summary>
        public static void Tint(SolidColorBrush b, Color to, double ms)
        {
            if (b == null || b.IsFrozen) return;
            if (ms <= 0) { b.BeginAnimation(SolidColorBrush.ColorProperty, null); b.Color = to; }
            else b.BeginAnimation(SolidColorBrush.ColorProperty, new ColorAnimation(to, TimeSpan.FromMilliseconds(ms)) { EasingFunction = new SineEase { EasingMode = EasingMode.EaseInOut } });
        }

        public static void Tint(GradientStop s, Color to, double ms)
        {
            if (s == null || s.IsFrozen) return;
            if (ms <= 0) { s.BeginAnimation(GradientStop.ColorProperty, null); s.Color = to; }
            else s.BeginAnimation(GradientStop.ColorProperty, new ColorAnimation(to, TimeSpan.FromMilliseconds(ms)) { EasingFunction = new SineEase { EasingMode = EasingMode.EaseInOut } });
        }

        public static TextBlock T(string text, double size = 13, Brush fg = null, bool head = false, FontWeight? weight = null, bool wrap = false)
        {
            var t = new TextBlock
            {
                Text = text ?? "",
                FontSize = size,
                Foreground = fg ?? Text,
                FontFamily = head ? Head : Body,
                FontWeight = weight ?? (head ? FontWeights.Bold : FontWeights.Normal),
            };
            if (wrap) t.TextWrapping = TextWrapping.Wrap;
            if (head) t.Text = t.Text.ToUpperInvariant();
            return t;
        }

        public static TextBlock Heading(string text, double size = 26) => T(text, size, Text, true);
        /// <summary>A section title, as the options list's separators: orange, bold, uppercase.</summary>
        public static TextBlock Label(string text) => T(text, G.P(22), Orange, true);
        /// <summary>A small grey caption over a number.</summary>
        public static TextBlock Caption(string text) => T(text, 11.5, Faint, true);
        public static TextBlock Para(string text, Brush fg = null, double size = 13) => T(text, size, fg ?? Dim, wrap: true);

        public static Button Primary(string text, Action click, double size = 15)
        {
            var b = new Button { Content = text.ToUpperInvariant(), Style = S("PrimaryButton"), FontSize = size };
            if (click != null) b.Click += (s, e) => click();
            return b;
        }

        public static Button Ghost(string text, Action click)
        {
            var b = new Button { Content = text.ToUpperInvariant(), Style = S("GhostButton") };
            if (click != null) b.Click += (s, e) => click();
            return b;
        }

        public static Button Flat(object content, Action click, string tip = null)
        {
            var b = new Button { Content = content, Style = S("FlatButton") };
            if (tip != null) b.ToolTip = tip;
            if (click != null) b.Click += (s, e) => click();
            return b;
        }

        /// <summary>A translucent box in the style of the options rows.</summary>
        public static Border Card(UIElement child, Thickness? pad = null) => Box.Of(child, pad);

        public static StackPanel Stack(params UIElement[] children) => Stack(Orientation.Vertical, children);
        public static StackPanel Row(params UIElement[] children) => Stack(Orientation.Horizontal, children);

        private static StackPanel Stack(Orientation o, UIElement[] children)
        {
            var p = new StackPanel { Orientation = o };
            foreach (var c in children) if (c != null) p.Children.Add(c);
            return p;
        }

        public static T M<T>(this T e, double l, double t, double r, double b) where T : FrameworkElement { e.Margin = new Thickness(l, t, r, b); return e; }
        public static T M<T>(this T e, double all) where T : FrameworkElement { e.Margin = new Thickness(all); return e; }
        public static T Tip<T>(this T e, string tip) where T : FrameworkElement { if (!string.IsNullOrEmpty(tip)) e.ToolTip = tip; return e; }
        public static T At<T>(this T e, int row, int col = 0, int colSpan = 1) where T : UIElement
        {
            Grid.SetRow(e, row); Grid.SetColumn(e, col); if (colSpan > 1) Grid.SetColumnSpan(e, colSpan); return e;
        }

        public static Grid Columns(params string[] widths)
        {
            var g = new Grid();
            foreach (var w in widths) g.ColumnDefinitions.Add(new ColumnDefinition { Width = Len(w) });
            return g;
        }

        public static GridLength Len(string w)
        {
            if (w == "*") return new GridLength(1, GridUnitType.Star);
            if (w == "auto") return GridLength.Auto;
            if (w.EndsWith("*")) return new GridLength(double.Parse(w.TrimEnd('*'), System.Globalization.CultureInfo.InvariantCulture), GridUnitType.Star);
            return new GridLength(double.Parse(w, System.Globalization.CultureInfo.InvariantCulture));
        }

        public static void AddRow(this Grid g, string height = "auto") => g.RowDefinitions.Add(new RowDefinition { Height = Len(height) });

        /// <summary>A coloured dot: state of a check.</summary>
        public static FrameworkElement Dot(Brush b, double size = 9) =>
            new Ellipse { Width = size, Height = size, Fill = b, VerticalAlignment = VerticalAlignment.Center };

        public static void FadeIn(UIElement e, double ms = 220, double fromY = 8)
        {
            var tt = new TranslateTransform(0, fromY);
            e.RenderTransform = tt;
            e.Opacity = 0;
            var ease = new CubicEase { EasingMode = EasingMode.EaseOut };
            e.BeginAnimation(UIElement.OpacityProperty, new DoubleAnimation(0, 1, TimeSpan.FromMilliseconds(ms)) { EasingFunction = ease });
            tt.BeginAnimation(TranslateTransform.YProperty, new DoubleAnimation(fromY, 0, TimeSpan.FromMilliseconds(ms * 1.3)) { EasingFunction = ease });
        }

        /// <summary>Mouse wheel: <paramref name="pxPerNotch"/> px a notch instead of WPF's 48, eased over a few frames.</summary>
        public static void FastWheel(ScrollViewer sv, double pxPerNotch)
        {
            double target = 0;
            bool running = false;
            void Step(object s, EventArgs e)
            {
                double cur = sv.VerticalOffset, d = target - cur;
                if (Math.Abs(d) < 0.5) { sv.ScrollToVerticalOffset(target); CompositionTarget.Rendering -= Step; running = false; return; }
                sv.ScrollToVerticalOffset(cur + d * 0.3);
            }
            sv.PreviewMouseWheel += (s, e) =>
            {
                if (sv.ScrollableHeight <= 0) return;
                if (!running) target = sv.VerticalOffset;
                target = Math.Max(0, Math.Min(sv.ScrollableHeight, target - e.Delta / 120.0 * pxPerNotch));
                e.Handled = true;
                if (!running) { running = true; CompositionTarget.Rendering += Step; }
            };
            sv.ScrollChanged += (s, e) => { if (!running) target = sv.VerticalOffset; };   // scroll bar, keys, ScrollToTop
        }

        public static ScrollViewer Scroll(UIElement content) => new ScrollViewer
        {
            Content = content,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            Padding = new Thickness(0, 0, 14, 0),
            Focusable = false,
        };

    }
}
