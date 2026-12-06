using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net.Http;
using System.Security.Cryptography;
using System.Threading;
using System.Threading.Tasks;

namespace BMVR.Launcher.Core
{
    public sealed class InstallResult
    {
        public int Replaced, Added, Unchanged, Removed, Kept;
        /// <summary>The running launcher was replaced by the release's: restart into <see cref="LauncherPath"/>.</summary>
        public bool LauncherReplaced;
        public string LauncherPath;
        public string Release;
    }

    /// <summary>
    /// Downloads a release zip, checks it, and installs it over the game folder.
    /// <list type="bullet">
    /// <item>Download: to %LOCALAPPDATA%\BlackMesaVR\downloads, size and GitHub's SHA-256 digest checked.</item>
    /// <item>Stage: unpacked into a folder of its own, the zip's top folder (drop-into-Black-Mesa-folder) dropped, every path
    ///   checked to stay inside, and d3d9.dll must be the mod's.</item>
    /// <item>Install (game closed, AGENTS.md rule 1): each file that changes is first renamed to *.bmvr-old (Windows lets a
    ///   running exe or loaded DLL be renamed, never overwritten), then the new one copied in; any failure puts everything back.
    ///   The player's own files (VR\config.txt and the tuning files) are never replaced. Files the previous install listed in
    ///   VR\installed-files.txt that the new release no longer ships are moved aside the same way.</item>
    /// <item>The launcher itself: replaced like any other file next to bms.exe and, when it runs from somewhere else, also
    ///   where it runs, so the caller can restart into the new one. *.bmvr-old files are deleted on the next start.</item>
    /// </list>
    /// </summary>
    public static class Updater
    {
        public const string OldSuffix = ".bmvr-old";
        public const string ManifestRel = @"VR\installed-files.txt";
        public const string TopFolder = "drop-into-Black-Mesa-folder";
        private static readonly HashSet<string> Protected = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
        {
            @"VR\config.txt", @"VR\viewmodel_offsets.txt", @"VR\ammo_hud.txt", @"bms\cfg\bmvr_local.cfg",
        };

        public static async Task<string> DownloadAsync(ReleaseAsset asset, IProgress<double> progress, CancellationToken ct)
        {
            var dir = AppPaths.Downloads;
            var final = Path.Combine(dir, Path.GetFileName(asset.Name));
            if (File.Exists(final) && asset.Sha256 != null && string.Equals(FileUtil.Sha256(final), asset.Sha256, StringComparison.OrdinalIgnoreCase))
            {
                Log.Info("Download: " + asset.Name + " already here, checksum ok");
                progress?.Report(1.0);
                return final;
            }
            var part = final + ".part";
            Log.Info("Download: " + asset.Url);
            using (var resp = await ReleaseFeed.Http.GetAsync(asset.Url, HttpCompletionOption.ResponseHeadersRead, ct).ConfigureAwait(false))
            {
                resp.EnsureSuccessStatusCode();
                long total = resp.Content.Headers.ContentLength ?? asset.Size;
                using (var src = await resp.Content.ReadAsStreamAsync().ConfigureAwait(false))
                using (var dst = new FileStream(part, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 16))
                using (var sha = SHA256.Create())
                {
                    var buf = new byte[1 << 16];
                    long done = 0;
                    int n;
                    var last = Stopwatch.StartNew();
                    while ((n = await src.ReadAsync(buf, 0, buf.Length, ct).ConfigureAwait(false)) > 0)
                    {
                        await dst.WriteAsync(buf, 0, n, ct).ConfigureAwait(false);
                        sha.TransformBlock(buf, 0, n, null, 0);
                        done += n;
                        if (total > 0 && last.ElapsedMilliseconds > 80) { progress?.Report((double)done / total); last.Restart(); }
                    }
                    sha.TransformFinalBlock(buf, 0, 0);
                    if (asset.Size > 0 && done != asset.Size)
                        throw new IOException($"the download stopped early ({FileUtil.HumanSize(done)} of {FileUtil.HumanSize(asset.Size)})");
                    var hex = FileUtil.Hex(sha.Hash);
                    if (asset.Sha256 != null && !string.Equals(hex, asset.Sha256, StringComparison.OrdinalIgnoreCase))
                        throw new IOException("the download does not match GitHub's checksum (damaged download): try again");
                    Log.Info("Download: " + FileUtil.HumanSize(done) + ", sha256 " + hex + (asset.Sha256 == null ? " (GitHub gave no digest)" : " ok"));
                }
            }
            if (File.Exists(final)) File.Delete(final);
            File.Move(part, final);
            progress?.Report(1.0);
            return final;
        }

        /// <summary>Unpacks the zip into a fresh staging folder and checks it; returns that folder.</summary>
        public static string Stage(string zipPath, string expectedRelease)
        {
            var staging = Path.Combine(AppPaths.Downloads, "staging");
            FileUtil.DeleteDirectory(staging);
            Directory.CreateDirectory(staging);
            var root = Path.GetFullPath(staging).TrimEnd('\\') + "\\";
            using (var zip = ZipFile.OpenRead(zipPath))
            {
                var files = zip.Entries.Where(e => e.FullName.Length > 0 && !e.FullName.EndsWith("/") && !e.FullName.EndsWith("\\")).ToList();
                if (files.Count == 0) throw new IOException("the release zip is empty");
                var names = files.Select(e => e.FullName.Replace('\\', '/')).ToList();
                string top = "";
                int slash = names[0].IndexOf('/');
                if (slash > 0)
                {
                    var t = names[0].Substring(0, slash + 1);
                    if (names.All(n => n.StartsWith(t, StringComparison.Ordinal))) top = t;
                }
                foreach (var e in files)
                {
                    var rel = e.FullName.Replace('\\', '/').Substring(top.Length);
                    if (rel.Length == 0 || rel.Contains(":") || rel.StartsWith("/") || rel.Split('/').Any(p => p == ".." || p == "."))
                        throw new IOException("the release zip holds a path outside its folder: " + e.FullName);
                    var target = Path.GetFullPath(Path.Combine(staging, rel.Replace('/', '\\')));
                    if (!target.StartsWith(root, StringComparison.OrdinalIgnoreCase))
                        throw new IOException("the release zip holds a path outside its folder: " + e.FullName);
                    Directory.CreateDirectory(Path.GetDirectoryName(target));
                    e.ExtractToFile(target, false);
                }
            }
            var dll = Path.Combine(staging, "d3d9.dll");
            if (!File.Exists(dll)) throw new IOException("the release zip has no d3d9.dll next to bms.exe");
            var rel2 = ModInstall.ReleaseOfDll(dll);
            if (rel2 == null) throw new IOException("the release's d3d9.dll is not the Black Mesa VR DLL");
            if (expectedRelease != null && !string.Equals(rel2, expectedRelease, StringComparison.OrdinalIgnoreCase))
                Log.Warn("Stage: the DLL says " + rel2 + ", the release is " + expectedRelease);
            Log.Info("Stage: " + Directory.GetFiles(staging, "*", SearchOption.AllDirectories).Length + " files, DLL " + rel2);
            return staging;
        }

        /// <summary>Installs a staged release; everything is undone on any failure (the error is passed on).</summary>
        /// <summary>The staged release ships a launcher that differs from the running one.</summary>
        public static bool StagedLauncherDiffers(string staging, string runningExe)
        {
            var staged = Path.Combine(staging, AppPaths.ExeName);
            if (!File.Exists(staged) || !File.Exists(runningExe)) return false;
            try { return !string.Equals(FileUtil.Sha256(staged), FileUtil.Sha256(runningExe), StringComparison.OrdinalIgnoreCase); }
            catch (Exception) { return false; }
        }

        /// <param name="updateLauncher">false: the release's launcher is left out (the player said no), the running one stays.</param>
        public static InstallResult Install(string staging, string gameDir, string runningExe, bool updateLauncher = true)
        {
            if (GameProcess.Running(gameDir).Count > 0) throw new InvalidOperationException("Black Mesa is running. Close the game, then install.");
            var res = new InstallResult { Release = ModInstall.ReleaseOfDll(Path.Combine(staging, "d3d9.dll")) };
            var done = new List<KeyValuePair<string, string>>();   // target, moved-aside old (null = new file)
            var newSet = new List<string>();
            string runningHashBefore = null;
            try { if (File.Exists(runningExe)) runningHashBefore = FileUtil.Sha256(runningExe); } catch (Exception) { }
            var shippedBefore = ReadManifest(gameDir);
            try
            {
                var stageRoot = staging.TrimEnd('\\') + "\\";
                foreach (var file in Directory.GetFiles(staging, "*", SearchOption.AllDirectories).OrderBy(f => f, StringComparer.OrdinalIgnoreCase))
                {
                    var rel = file.Substring(stageRoot.Length);
                    newSet.Add(rel);
                    var target = Path.Combine(gameDir, rel);
                    if (!updateLauncher && string.Equals(rel, AppPaths.ExeName, StringComparison.OrdinalIgnoreCase)) continue;
                    if (Protected.Contains(rel) && File.Exists(target)) { res.Kept++; continue; }
                    if (File.Exists(target) && FilesEqual(file, target)) { res.Unchanged++; continue; }
                    Directory.CreateDirectory(Path.GetDirectoryName(target));
                    string old = null;
                    if (File.Exists(target))
                    {
                        old = FreeOldName(target);
                        File.Move(target, old);
                        res.Replaced++;
                    }
                    else res.Added++;
                    done.Add(new KeyValuePair<string, string>(target, old));
                    File.Copy(file, target, false);
                }

                // The launcher where it runs, when that is not the game folder's copy.
                var stagedLauncher = Path.Combine(staging, AppPaths.ExeName);
                var gameLauncher = Path.Combine(gameDir, AppPaths.ExeName);
                if (updateLauncher && File.Exists(stagedLauncher) && runningHashBefore != null)
                {
                    var newHash = FileUtil.Sha256(stagedLauncher);
                    if (!string.Equals(newHash, runningHashBefore, StringComparison.OrdinalIgnoreCase))
                    {
                        if (!string.Equals(Path.GetFullPath(runningExe), Path.GetFullPath(gameLauncher), StringComparison.OrdinalIgnoreCase))
                        {
                            var old = FreeOldName(runningExe);
                            File.Move(runningExe, old);
                            done.Add(new KeyValuePair<string, string>(runningExe, old));
                            File.Copy(stagedLauncher, runningExe, false);
                        }
                        res.LauncherReplaced = true;
                        res.LauncherPath = runningExe;
                    }
                }

                var now = new HashSet<string>(newSet, StringComparer.OrdinalIgnoreCase);
                foreach (var rel in shippedBefore.Where(r => !now.Contains(r) && !Protected.Contains(r)))
                {
                    var target = Path.Combine(gameDir, rel);
                    if (!File.Exists(target)) continue;
                    var old = FreeOldName(target);
                    File.Move(target, old);
                    done.Add(new KeyValuePair<string, string>(target, old));
                    res.Removed++;
                }
                FileUtil.WriteAtomic(Path.Combine(gameDir, ManifestRel),
                    "# Files the Black Mesa VR launcher installed (" + res.Release + "); used to remove files a later release drops.\r\n"
                    + string.Join("\r\n", newSet) + "\r\n");
            }
            catch
            {
                for (int i = done.Count - 1; i >= 0; i--)
                {
                    var target = done[i].Key;
                    var old = done[i].Value;
                    try
                    {
                        if (old != null)
                        {
                            if (File.Exists(old)) { if (File.Exists(target)) File.Delete(target); File.Move(old, target); }
                        }
                        else if (File.Exists(target)) File.Delete(target);
                    }
                    catch (Exception e) { Log.Error("Rollback of " + target + " failed", e); }
                }
                Log.Warn("Install failed: every change put back (" + done.Count + " files)");
                throw;
            }
            Log.Info($"Installed {res.Release}: {res.Added} added, {res.Replaced} replaced, {res.Unchanged} unchanged, {res.Removed} removed, {res.Kept} of your files kept; launcher replaced: {res.LauncherReplaced}");
            return res;
        }

        /// <summary>Deletes the *.bmvr-old files an install left (in use = left for next time). Returns how many remain.</summary>
        public static int CleanupOld(string gameDir)
        {
            int left = 0;
            var dirs = new List<string> { AppPaths.ExeDir };
            if (gameDir != null) dirs.AddRange(new[] { gameDir, Path.Combine(gameDir, "bin"), Path.Combine(gameDir, "bin", "thirdparty", "dxvk-windows-x86"), Path.Combine(gameDir, "bms", "cfg") });
            var files = new List<string>();
            foreach (var d in dirs.Distinct(StringComparer.OrdinalIgnoreCase).Where(Directory.Exists))
                files.AddRange(Directory.GetFiles(d, "*" + OldSuffix + "*", SearchOption.TopDirectoryOnly));
            if (gameDir != null && Directory.Exists(Path.Combine(gameDir, "VR")))
                files.AddRange(Directory.GetFiles(Path.Combine(gameDir, "VR"), "*" + OldSuffix + "*", SearchOption.AllDirectories));
            foreach (var f in files)
            {
                try { File.SetAttributes(f, FileAttributes.Normal); File.Delete(f); }
                catch (Exception) { left++; }
            }
            if (files.Count > 0) Log.Info("Cleanup: " + (files.Count - left) + " old files deleted, " + left + " still in use");
            return left;
        }

        private static List<string> ReadManifest(string gameDir)
        {
            var path = Path.Combine(gameDir, ManifestRel);
            var list = new List<string>();
            if (!File.Exists(path)) return list;
            var root = Path.GetFullPath(gameDir).TrimEnd('\\') + "\\";
            foreach (var line in File.ReadAllLines(path))
            {
                var t = line.Trim();
                if (t.Length == 0 || t.StartsWith("#") || t.Contains(":") || t.StartsWith("\\") || t.Split('\\', '/').Any(p => p == ".." || p.Length == 0)) continue;
                if (!Path.GetFullPath(Path.Combine(gameDir, t)).StartsWith(root, StringComparison.OrdinalIgnoreCase)) continue;
                list.Add(t.Replace('/', '\\'));
            }
            return list;
        }

        private static bool FilesEqual(string a, string b)
        {
            var fa = new FileInfo(a);
            var fb = new FileInfo(b);
            return fa.Length == fb.Length && string.Equals(FileUtil.Sha256(a), FileUtil.Sha256(b), StringComparison.OrdinalIgnoreCase);
        }

        private static string FreeOldName(string target)
        {
            for (int i = 1; ; i++)
            {
                var name = target + OldSuffix + (i == 1 ? "" : i.ToString());
                if (!File.Exists(name)) return name;
                try { File.SetAttributes(name, FileAttributes.Normal); File.Delete(name); return name; }
                catch (Exception) { }
            }
        }
    }
}
