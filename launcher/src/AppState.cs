using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Threading;
using BMVR.Launcher.Core;

namespace BMVR.Launcher
{
    /// <summary>What every page shares: the game folder, the installed mod, the release feed, the game process and the session archive.</summary>
    public sealed class AppState : IDisposable
    {
        public readonly Prefs Prefs = Prefs.Load();
        public ModInstall Mod { get; private set; }
        public string InstalledRelease { get; private set; }
        /// <summary>For display: the release, or a dev build's commit and date (ModInstall.InstalledLabel).</summary>
        public string InstalledLabel { get; private set; }
        public UpdateInfo Updates { get; private set; }
        public bool Checking { get; private set; }
        public bool GameRunning { get; private set; }
        public DateTime? GameStartedAt { get; private set; }
        /// <summary>The game the launcher last started (true: Blue Shift) until that start has run and closed: sessions archived
        /// meanwhile (an earlier start's, saved late) do not take the window's picture and colours back to the other game.</summary>
        public bool? Launched { get; set; }
        private bool launchedRan;
        public List<SessionSummary> Sessions { get; private set; } = new List<SessionSummary>();

        public event Action ModChanged, UpdatesChanged, GameRunningChanged, SessionsChanged;

        private readonly DispatcherTimer poll;

        public AppState()
        {
            SetGameDir(Steam.FindGame(Prefs.GameDir), save: false);
            try { SessionStore.Prune(Prefs.KeepSessions); } catch (Exception e) { Log.Warn("prune sessions: " + e.Message); }
            Sessions = SessionStore.LoadAll();
            GameRunning = GameIsRunning();
            if (!GameRunning) ArchiveLatest(null);
            poll = new DispatcherTimer { Interval = TimeSpan.FromSeconds(2) };
            poll.Tick += (s, e) => Poll();
            poll.Start();
        }

        public void SetGameDir(string dir, bool save = true)
        {
            Mod = Steam.IsGameDir(dir) ? new ModInstall(dir) : null;
            RefreshMod();
            if (save && Mod != null) { Prefs.GameDir = Mod.GameDir; Prefs.Save(); }
            Log.Info("Game folder: " + (Mod?.GameDir ?? "not found") + ", mod " + (InstalledRelease ?? "not installed"));
        }

        /// <summary>Re-reads the installed release (after an install or repair).</summary>
        public void RefreshMod()
        {
            InstalledRelease = Mod?.InstalledRelease();
            InstalledLabel = InstalledRelease == null ? null : Mod.InstalledLabel() ?? InstalledRelease;
            ModChanged?.Invoke();
            if (Updates != null && Updates.All.Count > 0)
            {
                ReleaseFeed.Fill(Updates, Updates.All, InstalledRelease, Prefs.IncludeBetas);
                UpdatesChanged?.Invoke();
            }
        }

        public async Task CheckUpdatesAsync()
        {
            if (Checking) return;
            Checking = true;
            UpdatesChanged?.Invoke();
            UpdateInfo result;
            try
            {
                result = await ReleaseFeed.CheckAsync(InstalledRelease, Prefs.IncludeBetas, CancellationToken.None);
            }
            catch (Exception e)
            {
                Log.Warn("update check: " + e.Message);
                result = new UpdateInfo { Error = e.Message };
            }
            OnUi(() =>
            {
                Updates = result;
                if (result.Error == null) { Prefs.LastCheck = DateTime.Now.ToString("o"); Prefs.Save(); }
                Checking = false;
                UpdatesChanged?.Invoke();
            });
        }

        private readonly Dispatcher ui = Dispatcher.CurrentDispatcher;
        private void OnUi(Action a) { if (ui.CheckAccess()) a(); else ui.Invoke(a); }

        /// <summary>A newer release the player has not chosen to skip.</summary>
        public bool ShouldOfferUpdate =>
            Updates != null && Updates.UpdateAvailable && Updates.Newer[0].Tag != Prefs.SkippedRelease;

        private void Poll()
        {
            bool running = GameIsRunning();
            if (running == GameRunning) return;
            GameRunning = running;
            if (running) { GameStartedAt = DateTime.Now; if (Launched != null) launchedRan = true; }
            else
            {
                if (launchedRan) { Launched = null; launchedRan = false; }   // its own session comes next, and is the newest
                var started = GameStartedAt;
                GameStartedAt = null;
                ArchiveLatest(started);
                RefreshMod();
            }
            GameRunningChanged?.Invoke();
        }

        /// <summary>Dev renders (--snap, --showcase) show the launcher as before a launch, whatever the real game does.</summary>
        private bool GameIsRunning() => !App.Snapping && Mod != null && GameProcess.Running(Mod.GameDir).Count > 0;

        /// <summary>Copies the last game start's log into the session archive (in the background), once per log.</summary>
        public void ArchiveLatest(DateTime? started)
        {
            var mod = Mod;
            if (mod == null || App.Snapping) return;   // dev renders show their data folder's sessions only
            var runtime = OpenXr.Active()?.Name;
            int keep = Prefs.KeepSessions;
            Task.Run(() =>
            {
                try
                {
                    var s = SessionStore.ArchiveIfNew(mod, runtime, keep, started);
                    if (s == null) return;
                    var all = SessionStore.LoadAll();
                    ui.BeginInvoke(new Action(() => { Sessions = all; SessionsChanged?.Invoke(); }));
                }
                catch (Exception e) { Log.Warn("archive: " + e.Message); }
            });
        }

        public void ReloadSessions()
        {
            Sessions = SessionStore.LoadAll();
            SessionsChanged?.Invoke();
        }

        public void Dispose() => poll.Stop();
    }
}
