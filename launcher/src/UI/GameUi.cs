using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Media;
using System.Xml;
using System.Xml.Linq;
using BMVR.Launcher.Core;

namespace BMVR.Launcher.UI
{
    /// <summary>
    /// The game menu's own look, read from the player's Black Mesa (bms_misc_dir.vpk, bms_sounds_misc_dir.vpk): Noto Sans,
    /// the logo, the corner mark and the focus/click sounds. Copied once into %LOCALAPPDATA%\BlackMesaVR\gameui and
    /// copied again when the game's packs change. The launcher ships none of these; without the game it falls back
    /// to Windows fonts, plain-text title and no sounds.
    /// </summary>
    public static class GameUi
    {
        private const string Misc = "bms/bms_misc_dir.vpk", Sounds = "bms/bms_sounds_misc_dir.vpk", Textures = "bms/bms_textures_dir.vpk";
        private const string BsMisc = "bshift/bshift_misc_dir.vpk";
        /// <summary>The Xen still of the menu's background levels (materials/console, 512 x 512 stretched to 16:9): the
        /// background before any session names a chapter.</summary>
        private const string WallpaperVtf = "materials/console/background15_widescreen.vtf";
        private const string Manifest = "scripts/chapter_manifest.txt", ChapterBackgrounds = "scripts/chapterbackgrounds.txt";
        private const string Theme = "ui/themes/default/";
        public const string FocusWav = "sound/common/launch_glow1.wav", ClickWav = "sound/bms_objects/clickbeep/beep1.wav";
        private static readonly string[][] Files =
        {
            new[] { Misc, Theme + "fonts/notosans-regular.ttf" },
            new[] { Misc, Theme + "fonts/notosans-bold.ttf" },
            new[] { Misc, Theme + "fonts/notosans-light.ttf" },
            new[] { Misc, Theme + "images/logo.svg" },
            new[] { Misc, Theme + "images/logo-mark.svg" },
            new[] { Sounds, FocusWav },
            new[] { Sounds, ClickWav },
            new[] { Textures, WallpaperVtf },
            new[] { Misc, Manifest },
            new[] { Misc, ChapterBackgrounds },
            new[] { BsMisc, Manifest },   // only when the Blue Shift addon is installed
        };

        public static FontFamily Font { get; private set; }
        public static ImageSource Logo { get; private set; }
        /// <summary>The logo's orange (the lambda): animated with the window's accent.</summary>
        public static readonly SolidColorBrush LogoAccent = new SolidColorBrush(Ui.BlackMesaAccent);
        /// <summary>Blue Shift was played last: set on launch, then from the saved sessions with the wallpaper. The window takes Blue Shift's accent.</summary>
        public static bool BlueShift { get; set; }
        public static ImageSource Mark { get; private set; }
        /// <summary>The window's background: the menu still of the chapter played last (WallpaperFor), else the Xen still.</summary>
        public static ImageSource Wallpaper { get; private set; }
        private static string wallpaperKey;
        public static bool Loaded => Font != null;

        private static string Dir => Path.Combine(AppPaths.DataRoot, "gameui");
        private static string Local(string name) => Path.Combine(Dir, name.Replace('/', '\\'));
        /// <summary>Where a pack is: Black Mesa's under the game folder, Blue Shift's ("bshift/...") in the folder the game
        /// starts Blue Shift from (the Workshop item, Steam.BlueShiftDir). Null when Blue Shift is not installed.</summary>
        private static string Pack(string gameDir, string vpk)
        {
            if (gameDir == null) return null;
            if (!vpk.StartsWith("bshift/")) return Path.Combine(gameDir, vpk.Replace('/', '\\'));
            var bs = Steam.BlueShiftDir(gameDir);
            return bs == null ? null : Path.Combine(bs, vpk.Substring("bshift/".Length).Replace('/', '\\'));
        }

        /// <summary>Blue Shift's files go under bshift\ in the cache (its scripts have the same names as Black Mesa's).</summary>
        private static string Local(string vpk, string name) => Local(vpk.StartsWith("bshift/") ? "bshift/" + name : name);

        /// <summary>Copies what is missing or stale from the game, then loads whatever is in the cache. Never throws.</summary>
        public static void Load(string gameDir, IEnumerable<SessionSummary> sessions = null)
        {
            try { Refresh(gameDir); }
            catch (Exception e) { Log.Warn("game UI files: " + e.Message); }
            try
            {
                var fonts = Path.Combine(Dir, Theme.Replace('/', '\\') + "fonts") + "\\";
                if (Directory.Exists(fonts))
                {
                    var fams = Fonts.GetFontFamilies(new Uri(fonts)).ToList();
                    Font = fams.FirstOrDefault(f => f.FamilyNames.Values.Contains("Noto Sans"))
                        ?? fams.FirstOrDefault(f => f.FamilyNames.Values.Any(n => n.StartsWith("Noto Sans")));
                }
            }
            catch (Exception e) { Log.Warn("game fonts: " + e.Message); }
            Logo = Svg(Local(Theme + "images/logo.svg"), null);
            // The mark's fade, left to right, from component-wallpaper.qml: grey 179 at 0.32 % to grey 245 at 26.2 %.
            Mark = Svg(Local(Theme + "images/logo-mark.svg"), new LinearGradientBrush(
                Color.FromArgb(1, 179, 179, 179), Color.FromArgb(67, 245, 245, 245), new Point(0, 0), new Point(750, 0)) { MappingMode = BrushMappingMode.Absolute });
            Sfx.Load(Local(FocusWav), Local(ClickWav));
            UpdateWallpaper(gameDir, sessions);
            Log.Info("Game UI: font " + (Font != null ? "Noto Sans" : "fallback") + ", logo " + (Logo != null) + ", sounds " + Sfx.Available + ", wallpaper " + (Wallpaper != null));
        }

        private static void Refresh(string gameDir)
        {
            if (gameDir == null) return;
            bool Has(string vpk) => File.Exists(Pack(gameDir, vpk) ?? "");
            var stamp = string.Join(";", new[] { Misc, Sounds, Textures, BsMisc }.Select(v =>
            {
                var fi = new FileInfo(Pack(gameDir, v) ?? Path.Combine(gameDir, "none"));
                return fi.Exists ? v + "=" + fi.FullName + ":" + fi.Length + "@" + fi.LastWriteTimeUtc.Ticks : v + "=none";
            }));
            var stampFile = Path.Combine(Dir, "stamp.txt");
            bool fresh = File.Exists(stampFile) && File.ReadAllText(stampFile) == stamp && Files.All(f => File.Exists(Local(f[0], f[1])) || !Has(f[0]));
            if (fresh) return;
            // Chapter stills are copied when first shown (ChapterImage): drop them so they come from the new packs.
            foreach (var d in new[] { Local("materials"), Local("bshift/ui") })
                try { if (Directory.Exists(d)) Directory.Delete(d, true); } catch (Exception e) { Log.Warn("game UI: " + e.Message); }
            var packs = new Dictionary<string, Vpk>();
            foreach (var f in Files)
            {
                try
                {
                    if (!Has(f[0])) { if (f[0] != BsMisc) Log.Warn("game UI: no " + f[0]); continue; }
                    if (!packs.TryGetValue(f[0], out var vpk)) packs[f[0]] = vpk = new Vpk(Pack(gameDir, f[0]));
                    var data = vpk.Read(f[1]);
                    if (data == null) { Log.Warn("game UI: " + f[1] + " not in " + f[0]); continue; }
                    FileUtil.WriteAtomic(Local(f[0], f[1]), data);
                }
                catch (Exception e) { Log.Warn("game UI: " + f[1] + ": " + e.Message); }
            }
            Directory.CreateDirectory(Dir);
            File.WriteAllText(stampFile, stamp);
            Log.Info("Game UI files copied from " + gameDir);
        }

        // ------------------------------------------------------------------ the background of the chapter played last

        /// <summary>
        /// Sets Wallpaper to the menu still of the chapter of the newest map in the session archive (newest session first),
        /// as the game's scripts map them: chapter_manifest.txt (map prefix → chapter), then for Black Mesa
        /// chapterbackgrounds.txt (chapter → materials/console/backgroundNN_widescreen.vtf) and for Blue Shift its
        /// menu picture ui/bs_campaign/bg/bg0N.jpg (bg0N_1.jpg in versions before 2026-11). The Xen still when no session names a chapter.
        /// Returns whether the picture changed.
        /// </summary>
        public static bool UpdateWallpaper(string gameDir, IEnumerable<SessionSummary> sessions, bool? blueShift = null)
        {
            string[] pick = null;
            string why = null;
            bool lastBs = false;
            try
            {
                if (blueShift == null)   // the newest session says which game, even before it has a map (it is saved at the start)
                {
                    var newest = sessions?.FirstOrDefault();
                    if (newest != null) blueShift = newest.Game == "Blue Shift" || newest.Maps.Any(m => m.StartsWith("bs_", StringComparison.OrdinalIgnoreCase));
                }
                foreach (var s in sessions ?? Enumerable.Empty<SessionSummary>())
                {
                    for (int i = s.Maps.Count - 1; i >= 0 && pick == null; i--)
                    {
                        var map = s.Maps[i];
                        bool bs = s.Game == "Blue Shift" || map.StartsWith("bs_", StringComparison.OrdinalIgnoreCase);
                        if (blueShift != null && bs != blueShift) continue;   // only that game's sessions (a launch)
                        int ch = ChapterOf(Local(bs ? BsMisc : Misc, Manifest), map);
                        if (ch <= 0) continue;
                        why = (bs ? "Blue Shift" : "Black Mesa") + " chapter " + ch + " (" + map + ")";
                        lastBs = bs;
                        if (bs) { if (ch < 10) pick = new[] { BsMisc, "ui/bs_campaign/bg/bg0" + ch + ".jpg", "ui/bs_campaign/bg/bg0" + ch + "_1.jpg" }; }
                        else
                        {
                            var bg = BackgroundOf(Local(Misc, ChapterBackgrounds), ch);
                            if (bg != null) pick = new[] { Textures, "materials/console/" + bg + "_widescreen.vtf" };
                        }
                    }
                    if (pick != null) break;
                }
            }
            catch (Exception e) { Log.Warn("wallpaper: " + e.Message); }
            if (pick == null && blueShift == true)   // Blue Shift never played yet: its first chapter, not Black Mesa's Xen still
            { pick = new[] { BsMisc, "ui/bs_campaign/bg/bg01.jpg", "ui/bs_campaign/bg/bg01_1.jpg" }; why = "Blue Shift (no session yet)"; }
            BlueShift = blueShift ?? lastBs;
            var key = pick == null ? WallpaperVtf : pick[1];
            if (key == wallpaperKey && Wallpaper != null) return false;
            ImageSource img = null;
            for (int k = 1; pick != null && k < pick.Length && img == null; k++)   // the first name this version of the game has
                img = ChapterImage(gameDir, pick[0], pick[k], k == pick.Length - 1);
            if (img == null) { key = WallpaperVtf; img = Vtf(Local(WallpaperVtf)); why = null; }
            if (key == wallpaperKey && Wallpaper != null) return false;
            wallpaperKey = key;
            Wallpaper = img;
            if (why != null) Log.Info("Wallpaper: " + why);
            return true;
        }

        /// <summary>The chapter of a map: the longest chapter_manifest.txt key the map name starts with (Black Mesa lists
        /// prefixes like bm_c4a1a for bm_c4a1a1, Blue Shift whole names). 0 when none.</summary>
        private static int ChapterOf(string manifest, string map)
        {
            if (string.IsNullOrEmpty(map) || !File.Exists(manifest)) return 0;
            int best = 0, bestLen = 0;
            foreach (var line in File.ReadAllLines(manifest))
            {
                var m = Regex.Match(line, "^\\s*\"?([A-Za-z0-9_]+)\"?\\s+\"?(\\d+)\"?\\s*$");
                if (!m.Success) continue;
                var k = m.Groups[1].Value;
                if (k.Length > bestLen && map.StartsWith(k, StringComparison.OrdinalIgnoreCase)) { bestLen = k.Length; best = int.Parse(m.Groups[2].Value, CultureInfo.InvariantCulture); }
            }
            return best;
        }

        /// <summary>The background of a Black Mesa chapter from chapterbackgrounds.txt's "chapters" block; a chapter it
        /// does not list (20, the credits) takes the last one before it.</summary>
        private static string BackgroundOf(string file, int chapter)
        {
            if (!File.Exists(file)) return null;
            var text = File.ReadAllText(file);
            int a = text.IndexOf("\"chapters\"", StringComparison.OrdinalIgnoreCase);
            if (a < 0) return null;
            int open = text.IndexOf('{', a), close = open < 0 ? -1 : text.IndexOf('}', open);
            if (close < 0) return null;
            string best = null;
            int bestCh = 0;
            foreach (Match m in Regex.Matches(text.Substring(open, close - open), "(\\d+)\\s+\"(background\\d+)\""))
            {
                int c = int.Parse(m.Groups[1].Value, CultureInfo.InvariantCulture);
                if (c <= chapter && c > bestCh) { bestCh = c; best = m.Groups[2].Value; }
            }
            return best;
        }

        /// <summary>A chapter still from the cache, copied there from the game's pack the first time.</summary>
        private static ImageSource ChapterImage(string gameDir, string vpk, string path, bool lastTry = true)
        {
            var local = Local(vpk, path);
            try
            {
                if (!File.Exists(local))
                {
                    var pack = Pack(gameDir, vpk);
                    if (pack == null || !File.Exists(pack)) return null;
                    var data = new Vpk(pack).Read(path);
                    if (data == null) { if (lastTry) Log.Warn("wallpaper: " + path + " not in " + vpk); return null; }
                    FileUtil.WriteAtomic(local, data);
                }
                if (path.EndsWith(".vtf", StringComparison.OrdinalIgnoreCase)) return Vtf(local);
                var bi = new System.Windows.Media.Imaging.BitmapImage();
                bi.BeginInit();
                bi.CacheOption = System.Windows.Media.Imaging.BitmapCacheOption.OnLoad;
                bi.DecodePixelWidth = 1920;   // Blue Shift's are 3840x2160: 33 MB decoded, 8 MB at this size, still sharper than the window
                bi.UriSource = new Uri(local);
                bi.EndInit();
                bi.Freeze();
                return bi;
            }
            catch (Exception e) { Log.Warn("wallpaper: " + path + ": " + e.Message); return null; }
        }

        /// <summary>The largest mip of an uncompressed VTF (BGR888 or BGRA8888), which is stored last in the file.</summary>
        private static ImageSource Vtf(string path)
        {
            try
            {
                if (!File.Exists(path)) return null;
                var b = File.ReadAllBytes(path);
                if (b.Length < 80 || Encoding.ASCII.GetString(b, 0, 4) != "VTF\0") return null;
                int w = BitConverter.ToUInt16(b, 16), h = BitConverter.ToUInt16(b, 18), fmt = BitConverter.ToInt32(b, 52);
                int bpp = fmt == 3 ? 3 : fmt == 12 ? 4 : 0;
                if (bpp == 0 || w * h * bpp > b.Length) { Log.Warn("wallpaper: VTF format " + fmt + " not read"); return null; }
                var px = new byte[w * h * bpp];
                Array.Copy(b, b.Length - px.Length, px, 0, px.Length);
                var bmp = System.Windows.Media.Imaging.BitmapSource.Create(w, h, 96, 96, bpp == 3 ? PixelFormats.Bgr24 : PixelFormats.Bgra32, null, px, w * bpp);
                bmp.Freeze();
                // The menu stills are 16:9 pictures squeezed into a square texture: stretch them back.
                var wide = new System.Windows.Media.Imaging.TransformedBitmap(bmp, new ScaleTransform(16.0 / 9.0 * h / w, 1));
                wide.Freeze();
                return wide;
            }
            catch (Exception e) { Log.Warn("wallpaper: " + e.Message); return null; }
        }

        // ------------------------------------------------------------------ SVG (paths with fills and matrix/translate/scale only)

        private static ImageSource Svg(string path, Brush fillOverride)
        {
            try
            {
                if (!File.Exists(path)) return null;
                XElement root;
                using (var r = XmlReader.Create(path, new XmlReaderSettings { DtdProcessing = DtdProcessing.Ignore, XmlResolver = null }))
                    root = XElement.Load(r);
                var vb = ((string)root.Attribute("viewBox") ?? "0 0 100 100").Split(new[] { ' ', ',' }, StringSplitOptions.RemoveEmptyEntries).Select(N).ToArray();
                var box = new Rect(vb[0], vb[1], vb[2], vb[3]);
                var g = new DrawingGroup();
                g.Children.Add(new GeometryDrawing(Brushes.Transparent, null, new RectangleGeometry(box)));   // keeps the view box as the bounds
                Walk(root, Matrix.Identity, StyleOf(root, "fill-rule") ?? "nonzero", "black", g, fillOverride);
                g.ClipGeometry = new RectangleGeometry(box);
                bool accent = g.Children.OfType<GeometryDrawing>().Any(d => ReferenceEquals(d.Brush, LogoAccent));
                if (!accent) g.Freeze();   // freezing would freeze the shared accent brush too
                var img = new DrawingImage(g);
                if (!accent) img.Freeze();
                return img;
            }
            catch (Exception e) { Log.Warn("svg " + Path.GetFileName(path) + ": " + e.Message); return null; }
        }

        private static void Walk(XElement e, Matrix parent, string fillRule, string fill, DrawingGroup into, Brush fillOverride)
        {
            var m = Transform((string)e.Attribute("transform")) * parent;
            fillRule = StyleOf(e, "fill-rule") ?? fillRule;
            fill = StyleOf(e, "fill") ?? fill;
            if (e.Name.LocalName == "path" && e.Attribute("d") != null && fill != "none")
            {
                var geo = Geometry.Parse((fillRule == "evenodd" ? "F0 " : "F1 ") + (string)e.Attribute("d")).Clone();
                geo.Transform = new MatrixTransform(m);
                var brush = fillOverride ?? ParseColor(fill);
                if (fillOverride == null && brush is SolidColorBrush sb && sb.Color == Ui.BlackMesaAccent) brush = LogoAccent;   // the lambda follows the theme
                into.Children.Add(new GeometryDrawing(brush, null, geo));
            }
            foreach (var c in e.Elements()) Walk(c, m, fillRule, fill, into, fillOverride);
        }

        private static string StyleOf(XElement e, string prop)
        {
            var style = (string)e.Attribute("style");
            if (style != null)
                foreach (var part in style.Split(';'))
                {
                    var kv = part.Split(new[] { ':' }, 2);
                    if (kv.Length == 2 && kv[0].Trim() == prop) return kv[1].Trim();
                }
            return (string)e.Attribute(prop);
        }

        private static Matrix Transform(string t)
        {
            var m = Matrix.Identity;
            if (string.IsNullOrEmpty(t)) return m;
            foreach (Match x in Regex.Matches(t, @"(\w+)\s*\(([^)]*)\)"))
            {
                var a = x.Groups[2].Value.Split(new[] { ' ', ',' }, StringSplitOptions.RemoveEmptyEntries).Select(N).ToArray();
                Matrix step;
                switch (x.Groups[1].Value)
                {
                    case "matrix": step = new Matrix(a[0], a[1], a[2], a[3], a[4], a[5]); break;
                    case "translate": step = new Matrix(1, 0, 0, 1, a[0], a.Length > 1 ? a[1] : 0); break;
                    case "scale": step = new Matrix(a[0], 0, 0, a.Length > 1 ? a[1] : a[0], 0, 0); break;
                    default: continue;
                }
                m = step * m;   // the rightmost transform of the list applies first
            }
            return m;
        }

        private static Brush ParseColor(string c)
        {
            var rgb = Regex.Match(c, @"rgb\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)");
            var color = rgb.Success
                ? Color.FromRgb(byte.Parse(rgb.Groups[1].Value), byte.Parse(rgb.Groups[2].Value), byte.Parse(rgb.Groups[3].Value))
                : (Color)ColorConverter.ConvertFromString(c);
            var b = new SolidColorBrush(color);
            b.Freeze();
            return b;
        }

        private static double N(string s) => double.Parse(s, CultureInfo.InvariantCulture);
    }

    /// <summary>
    /// The menu's hover and click sounds (Theme.sounds.buttonFocused / buttonClicked), played through a small waveOut
    /// mixer: sounds overlap, and a hover sound cut short by the next one fades out over a few milliseconds instead of
    /// stopping mid-wave (which crackles).
    /// </summary>
    public static class Sfx
    {
        private const int Rate = 44100, Frames = 882, Buffers = 3;   // 20 ms buffers, the driver signals each one played
        private const float FocusGain = 0.2f, ClickGain = 0.26f;      // times Volume (0..1)
        private const int FadeIn = 88, FadeOut = 352;                  // 2 ms, 8 ms (also at a sound's own end)
        /// <summary>The player's menu-sound volume, 0 to 1 (launcher.json menu_volume).</summary>
        public static float Volume = 0.35f;
        private static short[] focus, click;                          // interleaved stereo at 44.1 kHz
        private static readonly List<Voice> voices = new List<Voice>();
        private static readonly AutoResetEvent wake = new AutoResetEvent(false);
        private static Thread thread;
        private static DateTime lastFocus;
        public static bool Available => focus != null && click != null;
        public static bool Enabled = true;

        private sealed class Voice { public short[] Data; public int Pos; public float Gain; public int Fade = -1; public bool Focus; }

        public static void Load(string focusWav, string clickWav)
        {
            focus = Read(focusWav);
            click = Read(clickWav);
        }

        public static void Focus()
        {
            if ((DateTime.Now - lastFocus).TotalMilliseconds < 35) return;
            lastFocus = DateTime.Now;
            Play(focus, FocusGain, true);
        }

        public static void Click() => Play(click, ClickGain, false);

        private static void Play(short[] data, float gain, bool isFocus)
        {
            if (!Enabled || data == null || App.Snapping) return;
            lock (voices)
            {
                if (isFocus) foreach (var v in voices) if (v.Focus && v.Fade < 0) v.Fade = FadeOut;   // the last hover fades out
                // Too many at once: the oldest still playing at full level fades out too (never cut mid-wave).
                if (voices.Count(v => v.Fade < 0) >= 5) voices.First(v => v.Fade < 0).Fade = FadeOut;
                if (voices.Count >= 12) voices.RemoveAt(0);   // only fading ones pile up this far; 8 ms each
                voices.Add(new Voice { Data = data, Gain = gain, Focus = isFocus });
            }
            if (thread == null) { thread = new Thread(Run) { IsBackground = true, Name = "menu sounds", Priority = ThreadPriority.AboveNormal }; thread.Start(); }
            wake.Set();
        }

        private static void Mix(short[] outBuf)
        {
            var acc = new float[outBuf.Length];
            lock (voices)
            {
                for (int n = voices.Count - 1; n >= 0; n--)
                {
                    var v = voices[n];
                    for (int i = 0; i < Frames; i++)
                    {
                        if (v.Pos + 1 >= v.Data.Length || v.Fade == 0) { v.Pos = v.Data.Length; break; }
                        float g = v.Gain;
                        int frame = v.Pos / 2, left = (v.Data.Length - v.Pos) / 2;
                        if (frame < FadeIn) g *= frame / (float)FadeIn;
                        if (left < FadeOut) g *= left / (float)FadeOut;   // the files do not all end at zero
                        g *= Volume;
                        if (v.Fade > 0) { g *= v.Fade / (float)FadeOut; v.Fade--; }
                        acc[i * 2] += v.Data[v.Pos] * g;
                        acc[i * 2 + 1] += v.Data[v.Pos + 1] * g;
                        v.Pos += 2;
                    }
                    if (v.Pos + 1 >= v.Data.Length) voices.RemoveAt(n);
                }
            }
            for (int i = 0; i < acc.Length; i++) outBuf[i] = (short)Math.Max(-32768, Math.Min(32767, acc[i]));
        }

        private static bool Idle { get { lock (voices) return voices.Count == 0; } }

        private static void Run()
        {
            try
            {
                var fmt = new WaveFormat { wFormatTag = 1, nChannels = 2, nSamplesPerSec = Rate, wBitsPerSample = 16, nBlockAlign = 4, nAvgBytesPerSec = Rate * 4 };
                var done = new AutoResetEvent(false);
                if (waveOutOpen(out var dev, -1, ref fmt, done.SafeWaitHandle.DangerousGetHandle(), IntPtr.Zero, 0x50000 /* CALLBACK_EVENT */) != 0) { Log.Warn("menu sounds: no audio device"); return; }
                int bytes = Frames * 4, hdrSize = Marshal.SizeOf(typeof(WaveHdr));
                int flagsAt = (int)Marshal.OffsetOf(typeof(WaveHdr), "dwFlags");
                var hdrs = new IntPtr[Buffers];
                var pcm = new short[Frames * 2];
                for (int b = 0; b < Buffers; b++)
                {
                    var h = new WaveHdr { lpData = Marshal.AllocHGlobal(bytes), dwBufferLength = (uint)bytes };
                    hdrs[b] = Marshal.AllocHGlobal(hdrSize);
                    Marshal.StructureToPtr(h, hdrs[b], false);
                    waveOutPrepareHeader(dev, hdrs[b], hdrSize);
                    Marshal.WriteInt32(hdrs[b], flagsAt, Marshal.ReadInt32(hdrs[b], flagsAt) | 1);   // WHDR_DONE: free to fill
                }
                // The stream keeps playing silence for a while after the last sound: a stream that runs dry right as a
                // sound ends (and starts again on the next hover) pops or hisses on many drivers, USB and headset audio
                // above all. Hovering through a menu stays inside one running stream.
                const int Linger = 4000 / 20;   // 4 s of 20 ms buffers
                int silence = 0;
                while (true)
                {
                    bool queued = false;
                    for (int b = 0; b < Buffers; b++)
                    {
                        int flags = Marshal.ReadInt32(hdrs[b], flagsAt);
                        if ((flags & 1) == 0) { queued = true; continue; }        // still playing
                        if (!Idle) silence = Linger;
                        else if (silence > 0) silence--;
                        else continue;
                        Mix(pcm);
                        var data = Marshal.ReadIntPtr(hdrs[b]);
                        Marshal.Copy(pcm, 0, data, pcm.Length);
                        Marshal.WriteInt32(hdrs[b], flagsAt, flags & ~1);
                        waveOutWrite(dev, hdrs[b], hdrSize);
                        queued = true;
                    }
                    if (!queued && Idle && silence == 0) wake.WaitOne();
                    else WaitHandle.WaitAny(new WaitHandle[] { done, wake }, 100);
                }
            }
            catch (Exception e) { Log.Warn("menu sounds: " + e.Message); }
        }

        /// <summary>A 16-bit PCM wave as interleaved stereo at 44.1 kHz (mono doubled, 22.05 kHz interpolated).</summary>
        private static short[] Read(string path)
        {
            try
            {
                if (!File.Exists(path)) return null;
                var d = File.ReadAllBytes(path);
                if (Encoding.ASCII.GetString(d, 0, 4) != "RIFF" || Encoding.ASCII.GetString(d, 8, 4) != "WAVE") return null;
                int ch = 0, rate = 0, bits = 0, tag = 0, dataAt = -1, dataLen = 0;
                for (int p = 12; p + 8 <= d.Length;)
                {
                    var id = Encoding.ASCII.GetString(d, p, 4);
                    int len = BitConverter.ToInt32(d, p + 4);
                    if (id == "fmt ") { tag = BitConverter.ToInt16(d, p + 8); ch = BitConverter.ToInt16(d, p + 10); rate = BitConverter.ToInt32(d, p + 12); bits = BitConverter.ToInt16(d, p + 22); }
                    else if (id == "data") { dataAt = p + 8; dataLen = Math.Min(len, d.Length - dataAt); }
                    p += 8 + len + (len & 1);
                }
                if (tag != 1 || bits != 16 || dataAt < 0 || (ch != 1 && ch != 2) || rate <= 0) return null;
                int inFrames = dataLen / (2 * ch);
                short S(int f, int c) => BitConverter.ToInt16(d, dataAt + (f * ch + (ch == 2 ? c : 0)) * 2);
                int outFrames = (int)((long)inFrames * Rate / rate);
                var o = new short[outFrames * 2];
                for (int f = 0; f < outFrames; f++)
                {
                    double src = (double)f * rate / Rate;
                    int a = (int)src, b = Math.Min(inFrames - 1, a + 1);
                    double t = src - a;
                    for (int c = 0; c < 2; c++) o[f * 2 + c] = (short)(S(a, c) * (1 - t) + S(b, c) * t);
                }
                return o;
            }
            catch (Exception e) { Log.Warn("sound " + Path.GetFileName(path) + ": " + e.Message); return null; }
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct WaveFormat { public short wFormatTag, nChannels; public int nSamplesPerSec, nAvgBytesPerSec; public short nBlockAlign, wBitsPerSample, cbSize; }

        [StructLayout(LayoutKind.Sequential)]
        private struct WaveHdr { public IntPtr lpData; public uint dwBufferLength, dwBytesRecorded; public IntPtr dwUser; public uint dwFlags, dwLoops; public IntPtr lpNext, reserved; }

        [DllImport("winmm.dll")] private static extern int waveOutOpen(out IntPtr dev, int id, ref WaveFormat fmt, IntPtr cb, IntPtr inst, int flags);
        [DllImport("winmm.dll")] private static extern int waveOutPrepareHeader(IntPtr dev, IntPtr hdr, int size);
        [DllImport("winmm.dll")] private static extern int waveOutWrite(IntPtr dev, IntPtr hdr, int size);
    }
}
