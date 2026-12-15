using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace BMVR.Launcher.Core
{
    /// <summary>Pictures in release notes, shown only when the player opens a release's notes. Strict on purpose (a
    /// hijacked account controls the notes): only this repo's GitHub picture hosts, https, each redirect checked, at
    /// most 8 MB, PNG or JPEG by their first bytes, at most 8000 px a side. Anything else stays on GitHub.</summary>
    public static class NoteImages
    {
        private const int MaxBytes = 8 << 20, MaxSide = 8000, ShowWidth = 1600;

        /// <summary>A picture line: Markdown ![alt](url), or the &lt;img ... src="url"&gt; GitHub's web editor inserts for an upload.</summary>
        private static readonly Regex Md = new Regex(@"^!\[[^\]]*\]\(([^)\s]+)\)$");
        private static readonly Regex Html = new Regex(@"^<img\b[^>]*?\bsrc\s*=\s*""([^""]+)""[^>]*>$", RegexOptions.IgnoreCase);
        private static readonly Regex S3Asset = new Regex(@"^github-production-user-asset-[0-9a-f]+\.s3\.amazonaws\.com$", RegexOptions.IgnoreCase);

        /// <summary>True when the line is a picture; url = its address (null when it is not one we load).</summary>
        public static bool IsPictureLine(string line, out string url)
        {
            url = null;
            var m = Md.Match(line);
            if (!m.Success) m = Html.Match(line);
            if (!m.Success) return false;
            var u = WebUtility.HtmlDecode(m.Groups[1].Value);
            if (Uri.TryCreate(u, UriKind.Absolute, out var uri) && Allowed(uri)) url = uri.AbsoluteUri;
            return true;
        }

        /// <summary>Where a picture may be named from: uploads to GitHub (user-attachments) or this repo's own files.</summary>
        private static bool Allowed(Uri u) =>
            u.Scheme == Uri.UriSchemeHttps && u.IsDefaultPort &&
            ((u.Host == "github.com" && u.AbsolutePath.StartsWith("/user-attachments/assets/", StringComparison.Ordinal)) ||
             (u.Host == "raw.githubusercontent.com" && u.AbsolutePath.StartsWith("/" + ReleaseFeed.Repo + "/", StringComparison.OrdinalIgnoreCase)));

        /// <summary>Where GitHub may redirect a picture to (its file storage).</summary>
        private static bool RedirectAllowed(Uri u) =>
            u.Scheme == Uri.UriSchemeHttps && u.IsDefaultPort &&
            (S3Asset.IsMatch(u.Host) || u.Host == "objects.githubusercontent.com" || u.Host == "private-user-images.githubusercontent.com" || Allowed(u));

        private static HttpClient client;
        private static HttpClient Http
        {
            get
            {
                if (client != null) return client;
                ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
                var h = new HttpClient(new HttpClientHandler { AllowAutoRedirect = false }) { Timeout = TimeSpan.FromSeconds(20) };
                h.DefaultRequestHeaders.UserAgent.ParseAdd("BMVR-Launcher/1.0");   // generic, nothing about the player
                return client = h;
            }
        }

        private static readonly Dictionary<string, Task<ImageSource>> cache = new Dictionary<string, Task<ImageSource>>();

        /// <summary>The picture, or null (not loadable: logged once). Cached for the launcher's run. Call on the UI thread.</summary>
        public static Task<ImageSource> LoadAsync(string url)
        {
            if (!cache.TryGetValue(url, out var t)) cache[url] = t = Load(url);
            return t;
        }

        private static async Task<ImageSource> Load(string url)
        {
            try
            {
                var bytes = await Fetch(new Uri(url)).ConfigureAwait(false);
                return bytes == null ? null : Decode(bytes, url);
            }
            catch (Exception e)
            {
                Log.Warn("Release notes picture " + url + ": " + e.Message);
                return null;
            }
        }

        private static async Task<byte[]> Fetch(Uri uri)
        {
            for (int hop = 0; hop < 3; hop++)
            {
                using (var resp = await Http.GetAsync(uri, HttpCompletionOption.ResponseHeadersRead).ConfigureAwait(false))
                {
                    if ((int)resp.StatusCode >= 300 && (int)resp.StatusCode < 400 && resp.Headers.Location != null)
                    {
                        var next = resp.Headers.Location.IsAbsoluteUri ? resp.Headers.Location : new Uri(uri, resp.Headers.Location);
                        if (!RedirectAllowed(next)) { Log.Warn("Release notes picture: redirect to " + next.Host + " not followed"); return null; }
                        uri = next;
                        continue;
                    }
                    if (!resp.IsSuccessStatusCode) { Log.Warn("Release notes picture: HTTP " + (int)resp.StatusCode + " for " + uri.Host); return null; }
                    if (resp.Content.Headers.ContentLength > MaxBytes) { Log.Warn("Release notes picture over 8 MB, not loaded"); return null; }
                    using (var s = await resp.Content.ReadAsStreamAsync().ConfigureAwait(false))
                    using (var ms = new MemoryStream())
                    {
                        var buf = new byte[81920];
                        int n;
                        while ((n = await s.ReadAsync(buf, 0, buf.Length).ConfigureAwait(false)) > 0)
                        {
                            if (ms.Length + n > MaxBytes) { Log.Warn("Release notes picture over 8 MB, not loaded"); return null; }
                            ms.Write(buf, 0, n);
                        }
                        return ms.ToArray();
                    }
                }
            }
            Log.Warn("Release notes picture: too many redirects");
            return null;
        }

        private static ImageSource Decode(byte[] b, string url)
        {
            bool png = b.Length > 24 && b[0] == 0x89 && b[1] == 0x50 && b[2] == 0x4E && b[3] == 0x47 && b[4] == 0x0D && b[5] == 0x0A && b[6] == 0x1A && b[7] == 0x0A;
            bool jpg = b.Length > 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF;
            if (!png && !jpg) { Log.Warn("Release notes picture " + url + ": not PNG or JPEG, left on GitHub"); return null; }
            // Size from the header first, so a huge picture is never decoded.
            var frame = BitmapFrame.Create(new MemoryStream(b), BitmapCreateOptions.DelayCreation | BitmapCreateOptions.IgnoreColorProfile, BitmapCacheOption.None);
            if (frame.PixelWidth <= 0 || frame.PixelHeight <= 0 || frame.PixelWidth > MaxSide || frame.PixelHeight > MaxSide)
            {
                Log.Warn("Release notes picture " + url + ": " + frame.PixelWidth + "x" + frame.PixelHeight + " px, not loaded");
                return null;
            }
            var bi = new BitmapImage();
            bi.BeginInit();
            bi.CacheOption = BitmapCacheOption.OnLoad;
            bi.CreateOptions = BitmapCreateOptions.IgnoreColorProfile;
            bi.StreamSource = new MemoryStream(b);
            if (frame.PixelWidth > ShowWidth) bi.DecodePixelWidth = ShowWidth;
            bi.EndInit();
            bi.Freeze();
            return bi;
        }
    }
}
