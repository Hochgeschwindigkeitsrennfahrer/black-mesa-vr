using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Media.Effects;
using System.Windows.Shapes;
using BMVR.Launcher.Core;

namespace BMVR.Launcher.UI
{
    /// <summary>
    /// The game menu's metrics and helpers. Sizes are the 1080p numbers of the game's QML (ui/themes/default/*.qml),
    /// times <see cref="Scale"/> for the launcher window.
    /// </summary>
    public static class G
    {
        public const double Scale = 0.7;
        public static double P(double v) => Math.Round(v * Scale * 2) / 2;

        public static readonly IEasingFunction OutQuad = new QuadraticEase { EasingMode = EasingMode.EaseOut };
        public static readonly IEasingFunction OutQuint = new QuinticEase { EasingMode = EasingMode.EaseOut };
        public static readonly Color White = Colors.White;
        public static readonly Color Dimmed = Color.FromRgb(0x88, 0x88, 0x88);
        public static Color Hl => Ui.OrangeColor;

        public static void To(IAnimatable target, DependencyProperty p, double to, double ms, IEasingFunction ease = null)
        {
            if (ms <= 0) { target.BeginAnimation(p, null); ((DependencyObject)target).SetValue(p, to); return; }
            target.BeginAnimation(p, new DoubleAnimation(to, TimeSpan.FromMilliseconds(ms)) { EasingFunction = ease });
        }

        public static void To(SolidColorBrush b, Color to, double ms) =>
            b.BeginAnimation(SolidColorBrush.ColorProperty, new ColorAnimation(to, TimeSpan.FromMilliseconds(ms)));

        /// <summary>Uppercase Noto Sans Bold, as nearly all of the menu's text.</summary>
        public static TextBlock Bold(string text, double size, Brush fg) => new TextBlock
        {
            Text = (text ?? "").ToUpperInvariant(), FontSize = size, FontWeight = FontWeights.Bold, FontFamily = Ui.Head, Foreground = fg,
            VerticalAlignment = VerticalAlignment.Center,
        };

        /// <summary>Every other pixel row at 35 % (the scan lines of the menu's highlight and glow).</summary>
        public static Brush Scanlines()
        {
            var g = new DrawingGroup();
            g.Children.Add(new GeometryDrawing(Brushes.Black, null, new RectangleGeometry(new Rect(0, 0, 1, 1))));
            g.Children.Add(new GeometryDrawing(new SolidColorBrush(Color.FromArgb(89, 0, 0, 0)), null, new RectangleGeometry(new Rect(0, 1, 1, 1))));
            var b = new DrawingBrush(g) { TileMode = TileMode.Tile, Viewport = new Rect(0, 0, 1, 2), ViewportUnits = BrushMappingMode.Absolute, Stretch = Stretch.Fill };
            RenderOptions.SetEdgeMode(b, EdgeMode.Aliased);
            b.Freeze();
            return b;
        }
    }

    /// <summary>A keyboard key as the game draws it when it has no prompt glyph (component-button-glyph.qml).</summary>
    public sealed class KeyCap : Border
    {
        public KeyCap(string key, double size)
        {
            Height = size;
            MinWidth = size;
            CornerRadius = new CornerRadius(Math.Ceiling(size * 0.15));
            Background = new SolidColorBrush(Color.FromRgb(0xdf, 0xe3, 0xe6));
            BorderBrush = new SolidColorBrush(Color.FromRgb(0x9a, 0xa3, 0xa8));
            BorderThickness = new Thickness(Math.Max(1, Math.Ceiling(size / 16)));
            Padding = new Thickness(Math.Ceiling(size * 0.2), 0, Math.Ceiling(size * 0.2), 0);
            VerticalAlignment = VerticalAlignment.Center;
            var t = G.Bold(key, Math.Ceiling(size * 0.5), new SolidColorBrush(Color.FromRgb(0x4a, 0x53, 0x58)));
            t.HorizontalAlignment = HorizontalAlignment.Center;
            Child = t;
        }
    }

    // ====================================================================== main menu (button-menu.qml)

    /// <summary>
    /// A main-menu entry. Highlighted: an orange bar fades in, a dark scan-line backdrop fades in behind the text, and the
    /// text turns orange with a glow and slides right (120 ms).
    /// </summary>
    public sealed class MenuItem : Grid
    {
        private readonly Rectangle bar, backdrop;
        private readonly TextBlock label;
        private readonly FrameworkElement labelHost;
        private readonly TranslateTransform shift = new TranslateTransform();
        private readonly DropShadowEffect glow;
        private readonly SolidColorBrush fg = new SolidColorBrush(Colors.White);
        private static readonly double BarX = G.P(3), BarW = G.P(9), Indent = G.P(12), IndentHi = G.P(35), Fade = G.P(60);
        public bool Highlighted { get; private set; }
        public event Action Clicked;

        public MenuItem(string text, UIElement badge = null)
        {
            Height = G.P(57);
            Background = Brushes.Transparent;
            Cursor = Cursors.Hand;
            backdrop = new Rectangle
            {
                Height = G.P(55), HorizontalAlignment = HorizontalAlignment.Left, Margin = new Thickness(BarX + BarW, 0, 0, 0), Opacity = 0,
                Fill = new LinearGradientBrush(new GradientStopCollection
                {
                    new GradientStop(Color.FromArgb(140, 0, 0, 0), 0), new GradientStop(Color.FromArgb(89, 0, 0, 0), 0.6), new GradientStop(Color.FromArgb(0, 0, 0, 0), 1),
                }, 0),
                OpacityMask = G.Scanlines(), IsHitTestVisible = false,
            };
            Children.Add(backdrop);
            bar = new Rectangle { Width = BarW, Height = G.P(55), Fill = Ui.Orange, HorizontalAlignment = HorizontalAlignment.Left, Margin = new Thickness(BarX, 0, 0, 0), Opacity = 0 };
            Children.Add(bar);

            label = G.Bold(text, G.P(30), fg);
            glow = new DropShadowEffect { Color = G.Hl, ShadowDepth = 0, BlurRadius = G.P(10) * 1.6, Opacity = 0 };
            label.Effect = glow;
            var raised = G.Bold(text, G.P(30), new SolidColorBrush(Color.FromArgb(0x60, 0, 0, 0)));   // Text.Raised
            raised.RenderTransform = new TranslateTransform(0, 1);
            var text2 = new Grid();
            text2.Children.Add(raised);
            text2.Children.Add(label);
            var host = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Center, RenderTransform = shift };
            host.Children.Add(text2);
            if (badge != null) host.Children.Add(badge);
            labelHost = host;
            shift.X = Indent;
            Children.Add(host);
            host.SizeChanged += (s, e) => backdrop.Width = Math.Max(0, IndentHi + host.ActualWidth + Fade - (BarX + BarW));
            MouseLeftButtonUp += (s, e) => { Sfx.Click(); Clicked?.Invoke(); };
            Ui.AccentChanged += (c, ms) =>   // the menu is built once per window
            {
                glow.BeginAnimation(DropShadowEffect.ColorProperty, ms > 0 ? new ColorAnimation(c, TimeSpan.FromMilliseconds(ms)) : null);
                if (ms <= 0) glow.Color = c;
                if (Highlighted) Ui.Tint(fg, c, ms);
            };
        }

        public void SetHighlighted(bool on, bool animate = true)
        {
            if (on == Highlighted) return;
            Highlighted = on;
            double ms = animate ? 120 : 0;
            G.To(bar, OpacityProperty, on ? 1 : 0, ms);
            G.To(backdrop, OpacityProperty, on ? 1 : 0, ms);
            G.To(glow, DropShadowEffect.OpacityProperty, on ? 0.7 : 0, ms);
            G.To(shift, TranslateTransform.XProperty, on ? IndentHi : Indent, ms, G.OutQuad);
            G.To(fg, on ? G.Hl : G.White, ms);
        }
    }

    /// <summary>The main menu: one entry highlighted at a time, the hovered one or else the open page's.</summary>
    public sealed class MenuList : StackPanel
    {
        private readonly List<MenuItem> items = new List<MenuItem>();
        private MenuItem current, hot;

        public MenuList() { Background = Brushes.Transparent; MouseLeave += (s, e) => { hot = null; Apply(false); }; }

        public MenuItem Add(MenuItem m, Action click)
        {
            items.Add(m);
            Children.Add(m);
            m.MouseEnter += (s, e) => { if (App.Snapping) return; hot = m; Apply(true); };
            m.Clicked += click;
            return m;
        }

        public void SetCurrent(MenuItem m) { current = m; Apply(false); }

        private void Apply(bool fromHover)
        {
            var h = hot ?? current;
            if (fromHover && h != null && !h.Highlighted) Sfx.Focus();
            foreach (var i in items) i.SetHighlighted(i == h);
        }
    }

    // ====================================================================== footer (component-footer.qml)

    /// <summary>One hint of the footer bar: an optional key and a white label; clickable hints dim on hover.</summary>
    public sealed class FooterHint
    {
        public string Label, Key;
        public Action Click;
        public FooterHint(string label, string key = null, Action click = null) { Label = label; Key = key; Click = click; }
    }

    /// <summary>The bar at the bottom right: orange fading in from the left, hints in white.</summary>
    public sealed class FooterBar : Border
    {
        private readonly StackPanel row = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        public IReadOnlyList<FooterHint> Hints { get; private set; } = new List<FooterHint>();

        public FooterBar()
        {
            Height = G.P(61);
            HorizontalAlignment = HorizontalAlignment.Right;
            VerticalAlignment = VerticalAlignment.Bottom;
            Margin = new Thickness(0, 0, 0, G.P(29));
            Padding = new Thickness(G.P(100), 0, G.P(24), 0);
            var c = G.Hl;
            var stops = new GradientStopCollection
            {
                new GradientStop(Color.FromArgb(0, c.R, c.G, c.B), 0), new GradientStop(Color.FromArgb(204, c.R, c.G, c.B), 0.77), new GradientStop(c, 1),
            };
            Background = new LinearGradientBrush(stops, 0);
            Ui.AccentChanged += (to, ms) =>   // one bar per window
            {
                Ui.Tint(stops[0], Color.FromArgb(0, to.R, to.G, to.B), ms);
                Ui.Tint(stops[1], Color.FromArgb(204, to.R, to.G, to.B), ms);
                Ui.Tint(stops[2], to, ms);
            };
            Child = row;
        }

        public void Set(IEnumerable<FooterHint> hints)
        {
            Hints = (hints ?? Enumerable.Empty<FooterHint>()).Where(h => h != null).ToList();
            row.Children.Clear();
            foreach (var h in Hints)
            {
                var p = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(row.Children.Count == 0 ? 0 : G.P(28), 0, 0, 0), Background = Brushes.Transparent };
                if (h.Key != null) p.Children.Add(new KeyCap(h.Key, G.P(34)) { Margin = new Thickness(0, 0, G.P(10), 0) });
                var t = G.Bold(h.Label, G.P(21), Brushes.White);
                p.Children.Add(t);
                if (h.Click != null)
                {
                    var hint = h;
                    p.Cursor = Cursors.Hand;
                    p.MouseEnter += (s, e) => { t.Opacity = 0.75; Sfx.Focus(); };
                    p.MouseLeave += (s, e) => t.Opacity = 1;
                    p.MouseLeftButtonUp += (s, e) => { Sfx.Click(); hint.Click(); };
                }
                row.Children.Add(p);
            }
            Visibility = Hints.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        }
    }

    // ====================================================================== page header (component-header.qml)

    /// <summary>A page title: an orange bar and the title in orange, tools on the right.</summary>
    public sealed class PageHeader : Grid
    {
        private readonly TextBlock title;

        public PageHeader(string text, UIElement right = null)
        {
            RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            var top = Ui.Columns("auto", "*", "auto");
            top.Children.Add(new Rectangle { Width = G.P(11), Height = G.P(85), Fill = Ui.Orange }.At(0, 0));
            title = G.Bold(text, G.P(44), Ui.Orange);
            title.Margin = new Thickness(G.P(34), 0, 0, 0);
            top.Children.Add(title.At(0, 1));
            if (right is FrameworkElement r) { r.VerticalAlignment = VerticalAlignment.Center; top.Children.Add(r.At(0, 2)); }
            Children.Add(top.At(0));
        }

        public string Title { set => title.Text = (value ?? "").ToUpperInvariant(); }
    }

    // ====================================================================== options list (component-optionslist*.qml)

    /// <summary>The right half of an option row. Focused = the row is the active one (orange).</summary>
    public abstract class OptionInput : Grid
    {
        private bool focused;
        public bool Focused { get => focused; set { if (focused == value) return; focused = value; OnFocus(); } }
        protected abstract void OnFocus();
        /// <summary>Left / right arrow keys on the focused row.</summary>
        public virtual void Step(int dir) { }

        protected OptionInput()
        {
            IsEnabledChanged += (s, e) => OnFocus();
        }

        protected Color TextColor => !IsEnabled ? G.Dimmed : Focused ? G.Hl : G.White;
    }

    /// <summary>The menu's triangle arrow button; 25 % opacity at the end of the range.</summary>
    public sealed class TriangleButton : Grid
    {
        private readonly Polygon tri;
        private bool can = true;
        public event Action Clicked;

        public TriangleButton(bool left)
        {
            Width = G.P(40);
            Background = Brushes.Transparent;
            Cursor = Cursors.Hand;
            double s = G.P(20);
            tri = new Polygon
            {
                Points = left ? new PointCollection { new Point(s * 0.8, 0), new Point(0, s / 2), new Point(s * 0.8, s) } : new PointCollection { new Point(0, 0), new Point(s * 0.8, s / 2), new Point(0, s) },
                Fill = new SolidColorBrush(Colors.White), HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center,
            };
            Children.Add(tri);
            MouseEnter += (s2, e) => { if (can && IsEnabled) G.To((SolidColorBrush)tri.Fill, G.Hl, 75); };
            MouseLeave += (s2, e) => G.To((SolidColorBrush)tri.Fill, G.White, 75);
            MouseLeftButtonDown += (s2, e) => e.Handled = true;
            MouseLeftButtonUp += (s2, e) => { if (can && IsEnabled) { Clicked?.Invoke(); e.Handled = true; } };
            IsEnabledChanged += (s2, e) => Fade();
        }

        public bool Can { get => can; set { can = value; Fade(); if (!value) G.To((SolidColorBrush)tri.Fill, G.White, 0); } }

        private void Fade() => G.To(tri, OpacityProperty, can && IsEnabled ? 1 : 0.25, IsLoaded ? 350 : 0);
    }

    /// <summary>"&lt; VALUE &gt;": steps through options; more than two show small segments under the value. A click on the value lists them all.</summary>
    public sealed class SelectInput : OptionInput
    {
        private readonly string[] options;
        private readonly TriangleButton left = new TriangleButton(true), right = new TriangleButton(false);
        private readonly TextBlock value;
        private readonly SolidColorBrush valueFg = new SolidColorBrush(Colors.White);
        private readonly Grid segs = new Grid();
        private readonly List<Rectangle> segRects = new List<Rectangle>();
        private int index;
        private string custom;
        public Func<int, bool> Usable = i => true;
        public event Action<int> Changed;

        public SelectInput(IEnumerable<string> items, double fontSize = 0)
        {
            options = items.ToArray();
            ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            ColumnDefinitions.Add(new ColumnDefinition());
            ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            Children.Add(left.At(0, 0));
            Children.Add(right.At(0, 2));
            left.Clicked += () => Step(-1);
            right.Clicked += () => Step(+1);

            value = G.Bold("", fontSize > 0 ? fontSize : G.P(22), valueFg);
            value.HorizontalAlignment = HorizontalAlignment.Center;
            value.TextTrimming = TextTrimming.CharacterEllipsis;
            var fit = new Viewbox { Child = value, StretchDirection = StretchDirection.DownOnly, Stretch = Stretch.Uniform, HorizontalAlignment = HorizontalAlignment.Center };
            var mid = new Grid { Background = Brushes.Transparent, Cursor = Cursors.Hand, VerticalAlignment = VerticalAlignment.Center };
            mid.Children.Add(fit);
            mid.MouseLeftButtonUp += (s, e) => { if (IsEnabled) OpenList(mid); };
            mid.ToolTip = options.Length > 2 ? "Click to pick from the list, or use the arrows" : null;
            var col = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
            col.Children.Add(mid);
            if (options.Length > 2 && options.Length <= 24)
            {
                double gap = G.P(5);
                for (int i = 0; i < options.Length; i++)
                {
                    segs.ColumnDefinitions.Add(new ColumnDefinition());
                    var r = new Rectangle { Height = Math.Max(2, Math.Round(G.P(3))), Opacity = 0.75, Fill = new SolidColorBrush(G.Dimmed), Margin = new Thickness(i == 0 ? 0 : gap / 2, 0, i == options.Length - 1 ? 0 : gap / 2, 0) };
                    segRects.Add(r);
                    segs.Children.Add(r.At(0, i));
                }
                segs.Margin = new Thickness(0, 2, 0, -4);
                col.Children.Add(segs);
            }
            Children.Add(col.At(0, 1));
            Update();
        }

        public int Index { get => custom != null ? -1 : index; set { index = Math.Max(0, Math.Min(options.Length - 1, value)); custom = null; Update(); } }

        /// <summary>Shows a value that is not one of the options (Custom); the arrows then step into the list.</summary>
        public void ShowCustom(string text) { custom = text; Update(); }

        public override void Step(int dir)
        {
            if (!IsEnabled || options.Length == 0) return;
            int i = custom != null ? (dir > 0 ? -1 : options.Length) : index;
            do i += dir; while (i >= 0 && i < options.Length && !Usable(i));
            if (i < 0 || i >= options.Length) return;
            Sfx.Click();
            Index = i;
            Changed?.Invoke(i);
        }

        private bool HasUsable(int from, int dir)
        {
            for (int i = from + dir; i >= 0 && i < options.Length; i += dir) if (Usable(i)) return true;
            return false;
        }

        private void Update()
        {
            value.Text = (custom ?? (options.Length > 0 ? options[index] : "")).ToUpperInvariant();
            left.Can = custom != null ? options.Length > 0 : HasUsable(index, -1);
            right.Can = custom != null ? options.Length > 0 : HasUsable(index, +1);
            OnFocus();
        }

        protected override void OnFocus()
        {
            G.To(valueFg, TextColor, 75);
            for (int i = 0; i < segRects.Count; i++)
                G.To((SolidColorBrush)segRects[i].Fill, i == index && custom == null ? (Focused && IsEnabled ? G.Hl : G.White) : G.Dimmed, 75);
        }

        private void OpenList(FrameworkElement anchor)
        {
            if (options.Length < 2) return;
            var panel = new StackPanel();
            var pop = new Popup { PlacementTarget = anchor, Placement = PlacementMode.Bottom, StaysOpen = false, AllowsTransparency = true, PopupAnimation = PopupAnimation.Fade };
            for (int i = 0; i < options.Length; i++)
            {
                int idx = i;
                bool sel = i == index && custom == null, ok = Usable(i);
                var fg = new SolidColorBrush(!ok ? G.Dimmed : sel ? G.Hl : G.White);
                var t = G.Bold(options[i], G.P(20), fg);
                var b = new Border { Child = t, Padding = new Thickness(G.P(16), G.P(7), G.P(24), G.P(7)), Background = Brushes.Transparent, BorderThickness = new Thickness(G.P(4), 0, 0, 0), BorderBrush = sel ? Ui.Orange : Brushes.Transparent };
                if (ok)
                {
                    b.Cursor = Cursors.Hand;
                    b.MouseEnter += (s, e) => { b.Background = new SolidColorBrush(Color.FromArgb(0x26, 255, 255, 255)); fg.Color = G.Hl; Sfx.Focus(); };
                    b.MouseLeave += (s, e) => { b.Background = Brushes.Transparent; fg.Color = sel ? G.Hl : G.White; };
                    b.MouseLeftButtonUp += (s, e) =>
                    {
                        pop.IsOpen = false;
                        if (idx == index && custom == null) return;
                        Sfx.Click();
                        Index = idx;
                        Changed?.Invoke(idx);
                    };
                }
                panel.Children.Add(b);
            }
            pop.Child = new Border
            {
                Background = new SolidColorBrush(Color.FromArgb(0xF2, 0x22, 0x22, 0x22)), BorderBrush = Ui.Orange, BorderThickness = new Thickness(G.P(2)),
                MinWidth = Math.Max(anchor.ActualWidth, 160), MaxHeight = 420,
                Child = new ScrollViewer { Content = panel, VerticalScrollBarVisibility = ScrollBarVisibility.Auto },
            };
            pop.IsOpen = true;
        }
    }

    /// <summary>A plain action as the right half of a row (a button the row's focus colours).</summary>
    public sealed class ActionInput : OptionInput
    {
        private readonly TextBlock t;
        private readonly SolidColorBrush fg = new SolidColorBrush(Colors.White);
        private readonly Action act;

        public ActionInput(string text, Action act)
        {
            this.act = act;
            Background = Brushes.Transparent;
            Cursor = Cursors.Hand;
            t = G.Bold(text, G.P(22), fg);
            t.HorizontalAlignment = HorizontalAlignment.Center;
            var p = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Center };
            p.Children.Add(t);
            Children.Add(p);
            MouseLeftButtonUp += (s, e) => { if (IsEnabled) { Sfx.Click(); act(); } };
        }

        public string Text { set => t.Text = (value ?? "").ToUpperInvariant(); }
        public override void Step(int dir) { if (dir > 0 && IsEnabled) { Sfx.Click(); act(); } }
        protected override void OnFocus() => G.To(fg, TextColor, 75);
    }

    /// <summary>
    /// One option: a full-width translucent box, the label on the left (45 %), the input on the right. The focused row
    /// gets a 2 px orange border and its label and value turn orange. A reset arrow shows when the value is not the default.
    /// </summary>
    public sealed class OptionRow : Grid
    {
        public readonly TextBlock Label;
        public readonly OptionInput Input;
        public string Description;
        private readonly SolidColorBrush labelFg = new SolidColorBrush(Colors.White);
        private readonly Border focusFrame;
        private readonly Button reset;
        private bool focused, disabled;
        public event Action<OptionRow, bool> FocusedByUser;

        public OptionRow(string label, OptionInput input, string description = null, Action onReset = null, double height = 0)
        {
            Input = input;
            Description = description;
            Height = height > 0 ? height : G.P(64);
            Margin = new Thickness(0, 0, 0, G.P(8));
            Background = Brushes.Transparent;
            Children.Add(new Border { Background = Ui.B("RowBg"), BorderBrush = Ui.B("RowLine"), BorderThickness = new Thickness(1) });
            focusFrame = new Border { BorderBrush = Ui.Orange, BorderThickness = new Thickness(G.P(2) < 2 ? 2 : G.P(2)), Opacity = 0 };
            Children.Add(focusFrame);
            var g = Ui.Columns("45*", "auto", "55*");
            Label = G.Bold(label, G.P(24), labelFg);
            Label.Margin = new Thickness(G.P(22), 0, 8, 0);
            Label.TextTrimming = TextTrimming.CharacterEllipsis;
            g.Children.Add(Label.At(0, 0));
            reset = Ui.Flat(new TextBlock { Text = "", FontFamily = new FontFamily("Segoe MDL2 Assets"), FontSize = 13 }, () => onReset?.Invoke(), "Back to the default");
            reset.Visibility = Visibility.Collapsed;
            reset.VerticalAlignment = VerticalAlignment.Center;
            reset.Margin = new Thickness(0, 0, 4, 0);
            g.Children.Add(reset.At(0, 1));
            if (input != null)
            {
                input.Margin = new Thickness(0, 0, G.P(16), 0);
                g.Children.Add(input.At(0, 2));
            }
            Children.Add(g);
            MouseEnter += (s, e) => { if (!App.Snapping) SetFocus(true, true); };
        }

        public bool IsFocused => focused;

        public void SetFocus(bool on, bool byUser)
        {
            if (on == focused) return;
            focused = on;
            focusFrame.Opacity = on ? 1 : 0;
            Paint();
            if (Input != null) Input.Focused = on;
            if (on && byUser) Sfx.Focus();
            if (on) FocusedByUser?.Invoke(this, byUser);
        }

        public bool Changed { set => reset.Visibility = value ? Visibility.Visible : Visibility.Collapsed; }

        public bool Disabled
        {
            get => disabled;
            set { disabled = value; if (Input != null) Input.IsEnabled = !value; Paint(); }
        }

        private void Paint() => G.To(labelFg, disabled ? G.Dimmed : focused ? G.Hl : G.White, 75);
    }

    /// <summary>
    /// A scrolling list of option rows with section labels in orange, and the focused row's description under it.
    /// Up / Down move the focus, Left / Right change the value.
    /// </summary>
    public sealed class OptionsList : Grid
    {
        public readonly StackPanel Rows = new StackPanel();
        public readonly ScrollViewer Scroller;
        private readonly TextBlock desc;
        private readonly List<OptionRow> rows = new List<OptionRow>();
        private OptionRow focused;
        private bool first = true;

        public OptionsList(bool description = true)
        {
            RowDefinitions.Add(new RowDefinition());
            RowDefinitions.Add(new RowDefinition { Height = description ? new GridLength(G.P(92)) : new GridLength(0) });
            Scroller = Ui.Scroll(Rows);
            Scroller.Padding = new Thickness(0, 0, G.P(34) - 6, 0);
            Children.Add(Scroller.At(0));
            desc = new TextBlock
            {
                FontFamily = Ui.Body, FontSize = G.P(18), Foreground = Brushes.White, TextWrapping = TextWrapping.Wrap, TextTrimming = TextTrimming.WordEllipsis,
                Margin = new Thickness(0, G.P(10), G.P(34), 0), VerticalAlignment = VerticalAlignment.Top,
                LineStackingStrategy = LineStackingStrategy.BlockLineHeight, LineHeight = Math.Round(G.P(18) * 1.4), MaxHeight = Math.Round(G.P(18) * 1.4) * 3 + 1,
            };
            Children.Add(desc.At(1));
        }

        public void Clear()
        {
            Rows.Children.Clear();
            rows.Clear();
            focused = null;
            first = true;
            desc.Text = "";
        }

        public OptionRow Add(OptionRow r)
        {
            Rows.Children.Add(r);
            rows.Add(r);
            r.FocusedByUser += OnFocused;
            if (first) { first = false; r.SetFocus(true, false); }
            return r;
        }

        public void Separator(string text)
        {
            var t = G.Bold(text, G.P(22), Ui.Orange);
            t.VerticalAlignment = VerticalAlignment.Bottom;
            t.Margin = new Thickness(G.P(2), 0, 0, G.P(12));
            var h = new Grid { Height = Rows.Children.Count == 0 ? G.P(40) : G.P(72) };
            h.Children.Add(t);
            Rows.Children.Add(h);
        }

        public void AddElement(UIElement e) => Rows.Children.Add(e);

        public string Description { set => desc.Text = value ?? ""; }

        private void OnFocused(OptionRow r, bool byUser)
        {
            if (focused != null && focused != r) focused.SetFocus(false, false);
            focused = r;
            desc.Text = r.Description ?? "";
        }

        /// <summary>Arrow keys from the page; false when not handled (no rows, or typing).</summary>
        public bool Key(Key k)
        {
            if (rows.Count == 0 || Keyboard.FocusedElement is TextBox) return false;
            int i = focused == null ? -1 : rows.IndexOf(focused);
            if (k == System.Windows.Input.Key.Down || k == System.Windows.Input.Key.Up)
            {
                int d = k == System.Windows.Input.Key.Down ? 1 : -1;
                int j = i < 0 ? 0 : Math.Max(0, Math.Min(rows.Count - 1, i + d));
                if (j == i) return true;
                rows[j].SetFocus(true, true);
                rows[j].BringIntoView(new Rect(0, -G.P(40), rows[j].ActualWidth, rows[j].ActualHeight + G.P(80)));
                return true;
            }
            if ((k == System.Windows.Input.Key.Left || k == System.Windows.Input.Key.Right) && focused?.Input != null)
            {
                focused.Input.Step(k == System.Windows.Input.Key.Right ? 1 : -1);
                return true;
            }
            if ((k == System.Windows.Input.Key.Enter || k == System.Windows.Input.Key.Space) && focused?.Input is ActionInput a) { a.Step(1); return true; }
            return false;
        }
    }

    /// <summary>A box in the rows' style for free content (cards on the pages).</summary>
    public static class Box
    {
        public static Border Of(UIElement child, Thickness? pad = null) => new Border
        {
            Background = Ui.B("Panel"), BorderBrush = Ui.B("RowLine"), BorderThickness = new Thickness(1),
            Padding = pad ?? new Thickness(G.P(22), G.P(18), G.P(22), G.P(18)), Child = child,
        };
    }
}

namespace BMVR.Launcher.UI
{
    /// <summary>Common option rows.</summary>
    public static class Opt
    {
        /// <summary>"&lt; NO / YES &gt;" (or two names), as the game's on/off options.</summary>
        public static OptionRow Toggle(string label, bool value, Action<bool> set, string description = null, string off = "No", string on = "Yes")
        {
            var sel = new SelectInput(new[] { off, on }) { Index = value ? 1 : 0 };
            sel.Changed += i => set(i == 1);
            return new OptionRow(label, sel, description);
        }

        /// <summary>A row whose right half is an action ("OPEN", "EXPORT").</summary>
        public static OptionRow Action(string label, string button, Action act, string description = null) =>
            new OptionRow(label, new ActionInput(button, act), description);
    }
}
