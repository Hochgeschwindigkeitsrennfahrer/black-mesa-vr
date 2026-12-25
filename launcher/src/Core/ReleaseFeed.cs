using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

namespace BMVR.Launcher.Core
{
    /// <summary>The release zip: shown (name, size), never downloaded by the launcher.</summary>
    public sealed class ReleaseAsset
    {
        public string Name;
        public long Size;
    }

    /// <summary>One GitHub release of the mod.</summary>
    public sealed class Release
    {
        public string Tag;
        public string Name;
        public string Body;
        public bool Prerelease;
        public DateTime Published;
        public ReleaseAsset Zip;

        /// <summary>The release's page, built from the fixed repository and the tag (never a link from the feed).</summary>
        public string PageUrl => ReleaseFeed.PageUrl + "/tag/" + Uri.EscapeDataString(Tag);

        public bool IsStable => !Prerelease && Tag.StartsWith("stable-", StringComparison.OrdinalIgnoreCase);
        public bool IsBeta => Prerelease && Tag.IndexOf("beta", StringComparison.OrdinalIgnoreCase) >= 0;

        /// <summary>The name without the channel prefix ("Stable: x" -> "x").</summary>
        public string Title
        {
            get
            {
                var n = string.IsNullOrWhiteSpace(Name) ? Tag : Name.Trim();
                var m = Regex.Match(n, @"^(Stable|Beta|Experimental beta|Stable hotfix[^:]*)\s*:\s*", RegexOptions.IgnoreCase);
                return m.Success ? n.Substring(m.Length) : n;
            }
        }

        /// <summary>The main additions: per "## heading", the bold leads of its bullets ("- **Magazines by hand.** ..." -> "Magazines by hand").</summary>
        public ReleaseNotes Notes => ReleaseNotes.Parse(Body);
    }

    public sealed class ReleaseNotes
    {
        public string Intro;   // the bold first paragraph, plain text
        public readonly List<KeyValuePair<string, List<string>>> Sections = new List<KeyValuePair<string, List<string>>>();

        private static readonly Regex Bold = new Regex(@"\*\*(.+?)\*\*");
        private static readonly Regex Link = new Regex(@"\[([^\]]+)\]\([^)]+\)");

        public static string Plain(string md)
        {
            if (md == null) return "";
            var s = Link.Replace(md, "$1");
            s = s.Replace("**", "").Replace("`", "");
            return s.Trim();
        }

        public static ReleaseNotes Parse(string body)
        {
            var n = new ReleaseNotes();
            if (string.IsNullOrEmpty(body)) return n;
            var lines = body.Replace("\r", "").Split('\n');
            List<string> cur = null;
            foreach (var raw in lines)
            {
                var line = raw.Trim();
                if (line.Length == 0) continue;
                // Pictures are not part of the summary (the open notes show them: NoteImages). Markdown ![..](..) or
                // the <img ...> tag GitHub's web editor inserts for an upload.
                if (Regex.IsMatch(line, @"!\[[^\]]*\]\(([^)\s]+)\)|<img\b", RegexOptions.IgnoreCase)) continue;
                if (line.StartsWith("#"))
                {
                    cur = new List<string>();
                    n.Sections.Add(new KeyValuePair<string, List<string>>(Plain(line.TrimStart('#')), cur));
                    continue;
                }
                if (line.StartsWith("- ") || line.StartsWith("* "))
                {
                    var item = line.Substring(2).Trim();
                    var b = Bold.Match(item);
                    string lead = b.Success && b.Index < 3 ? Plain(b.Groups[1].Value).TrimEnd('.', ':', ',', ';') : FirstSentence(Plain(item));
                    if (cur == null)
                    {
                        cur = new List<string>();
                        n.Sections.Add(new KeyValuePair<string, List<string>>("Changes", cur));
                    }
                    if (lead.Length > 0) cur.Add(lead);
                    continue;
                }
                if (n.Intro == null && n.Sections.Count == 0) n.Intro = Plain(line);
            }
            return n;
        }

        private static string FirstSentence(string s)
        {
            int i = s.IndexOfAny(new[] { '.', ':', ';' });
            if (i > 10 && i < 90) return s.Substring(0, i);
            return s.Length > 90 ? s.Substring(0, 87).TrimEnd() + "…" : s;
        }
    }

    /// <summary>What an update check found.</summary>
    public sealed class UpdateInfo
    {
        public List<Release> All = new List<Release>();          // the channel's releases, newest first
        public Release Installed;                                 // the installed release in the feed, or null
        public List<Release> Newer = new List<Release>();         // newer than the installed one, newest first
        public Release Latest => All.FirstOrDefault(r => r.Zip != null);
        public bool UpdateAvailable => Newer.Count > 0 && Newer[0].Zip != null;
        public bool FromCache;
        public string Error;
    }

    /// <summary>
    /// The mod's GitHub releases, to tell the player that a newer one is out. The launcher downloads and installs nothing:
    /// a compromised GitHub account must not be able to put files on players' machines through it. The player gets the
    /// release from its page (built from <see cref="Repo"/> and the tag). Asks api.github.com with the last answer's ETag (a 304 does not count against
    /// GitHub's 60 requests an hour for anonymous clients) and keeps the answer in releases.json for offline starts.
    /// </summary>
    public static class ReleaseFeed
    {
        public const string Repo = "Hochgeschwindigkeitsrennfahrer/black-mesa-vr";
        public static string ApiUrl => "https://api.github.com/repos/" + Repo + "/releases?per_page=60";
        public static string PageUrl => "https://github.com/" + Repo + "/releases";
        public static string IssuesUrl => "https://github.com/" + Repo + "/issues";

        private static HttpClient client;
        public static HttpClient Http
        {
            get
            {
                if (client != null) return client;
                ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
                var h = new HttpClient(new HttpClientHandler { AutomaticDecompression = DecompressionMethods.GZip | DecompressionMethods.Deflate });
                h.Timeout = TimeSpan.FromSeconds(20);
                // Generic client name; nothing about the player.
                h.DefaultRequestHeaders.UserAgent.ParseAdd("BMVR-Launcher/1.0");
                client = h;
                return h;
            }
        }

        public static async Task<UpdateInfo> CheckAsync(string installedTag, bool includeBetas, CancellationToken ct)
        {
            var info = new UpdateInfo();
            List<Release> all = null;
            Dictionary<string, object> cache = null;
            try { if (File.Exists(AppPaths.ReleaseCache)) cache = Json.Parse(File.ReadAllText(AppPaths.ReleaseCache)) as Dictionary<string, object>; }
            catch (Exception) { cache = null; }
            try
            {
                using (var req = new HttpRequestMessage(HttpMethod.Get, ApiUrl))
                {
                    req.Headers.Accept.ParseAdd("application/vnd.github+json");
                    var etag = Json.Str(cache, "etag");
                    if (!string.IsNullOrEmpty(etag) && Json.Arr(cache, "releases") != null) req.Headers.TryAddWithoutValidation("If-None-Match", etag);
                    using (var resp = await Http.SendAsync(req, ct).ConfigureAwait(false))
                    {
                        if (resp.StatusCode == HttpStatusCode.NotModified)
                        {
                            all = FromJson(Json.Arr(cache, "releases"));
                            Log.Info("Release feed: not modified (" + all.Count + " releases cached)");
                        }
                        else
                        {
                            var text = await resp.Content.ReadAsStringAsync().ConfigureAwait(false);
                            if (!resp.IsSuccessStatusCode)
                                throw new HttpRequestException("GitHub answered " + (int)resp.StatusCode + " " + resp.ReasonPhrase
                                    + (resp.StatusCode == HttpStatusCode.Forbidden ? " (rate limit: try again in an hour)" : ""));
                            var arr = Json.Parse(text) as List<object> ?? throw new FormatException("release feed is not a list");
                            all = FromJson(arr);
                            var store = new Dictionary<string, object>(StringComparer.Ordinal)
                            {
                                ["etag"] = resp.Headers.ETag?.Tag ?? "",
                                ["fetched"] = DateTime.UtcNow.ToString("o"),
                                ["releases"] = arr,
                            };
                            FileUtil.WriteAtomic(AppPaths.ReleaseCache, Json.Write(store, false));
                            Log.Info("Release feed: " + all.Count + " releases from GitHub");
                        }
                    }
                }
            }
            catch (Exception e) when (!(e is OperationCanceledException) || !ct.IsCancellationRequested)
            {
                info.Error = e is TaskCanceledException ? "GitHub did not answer in time." : e.Message;
                Log.Warn("Release feed: " + info.Error);
                var cached = Json.Arr(cache, "releases");
                if (cached == null) return info;
                all = FromJson(cached);
                info.FromCache = true;
            }
            Fill(info, all, installedTag, includeBetas);
            return info;
        }

        public static void Fill(UpdateInfo info, List<Release> all, string installedTag, bool includeBetas)
        {
            info.All = all.Where(r => r.IsStable || (includeBetas && r.IsBeta)).OrderByDescending(r => r.Published).ToList();
            var installed = all.FirstOrDefault(r => string.Equals(r.Tag, installedTag, StringComparison.OrdinalIgnoreCase));
            info.Installed = installed;
            if (installed != null)
                info.Newer = info.All.Where(r => r.Published > installed.Published && r.Zip != null).ToList();
            else if (installedTag == null)
                info.Newer = info.All.Where(r => r.Zip != null).Take(1).ToList();   // not installed: the latest is the "update"
            else
                info.Newer = new List<Release>();   // dev build or a release the feed does not know: never pushed
        }

        private static readonly Regex TagShape = new Regex(@"^[A-Za-z0-9][A-Za-z0-9._\-]{0,63}$", RegexOptions.CultureInvariant);

        public static List<Release> FromJson(List<object> arr)
        {
            var list = new List<Release>();
            if (arr == null) return list;
            foreach (var o in arr)
            {
                if (Json.Bool(o, "draft")) continue;
                var r = new Release
                {
                    Tag = Json.Str(o, "tag_name", ""),
                    Name = Json.Str(o, "name", ""),
                    Body = Json.Str(o, "body", ""),
                    Prerelease = Json.Bool(o, "prerelease"),
                };
                DateTime.TryParse(Json.Str(o, "published_at", Json.Str(o, "created_at", "")), CultureInfo.InvariantCulture,
                    DateTimeStyles.AdjustToUniversal | DateTimeStyles.AssumeUniversal, out r.Published);
                foreach (var a in Json.Arr(o, "assets") ?? new List<object>())
                {
                    var name = Json.Str(a, "name", "");
                    if (!name.EndsWith(".zip", StringComparison.OrdinalIgnoreCase) || name.IndexOf("Black-Mesa-VR", StringComparison.OrdinalIgnoreCase) < 0) continue;
                    r.Zip = new ReleaseAsset { Name = name, Size = (long)Json.Num(a, "size") };
                    break;
                }
                if (TagShape.IsMatch(r.Tag)) list.Add(r);
            }
            return list;
        }
    }
}
