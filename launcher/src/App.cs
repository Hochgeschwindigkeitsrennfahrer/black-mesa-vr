using System;
using System.Diagnostics;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Threading;
using BMVR.Launcher.Core;
using BMVR.Launcher.UI;

namespace BMVR.Launcher
{
    /// <summary>
    /// Entry point. One launcher per Windows user: a second start brings the first window forward.
    /// </summary>
    public static class App
    {
        public static AppState State { get; private set; }
        /// <summary>--snap: rendering pages to pictures (no sounds).</summary>
        public static bool Snapping { get; private set; }
        private static Mutex single;
        private const string MutexName = @"Local\BMVR-Launcher";
        private const string ActivateName = @"Local\BMVR-Launcher-Activate";

        [STAThread]
        public static int Main(string[] args)
        {
            string page = null, snap = null;
            bool showcase = false;
            for (int i = 0; i < args.Length; i++)
            {
                if (args[i] == "--page" && i + 1 < args.Length) page = args[++i];
                else if (args[i] == "--showcase" && i + 1 < args.Length) { snap = args[++i]; showcase = true; }   // dev: record the README GIF's frames
                else if (args[i] == "--snap" && i + 1 < args.Length) snap = args[++i];   // dev: render every page to PNGs, then quit
            }

            single = new Mutex(false, MutexName);
            bool owned;
            try { owned = snap != null || single.WaitOne(0); }   // --snap/--showcase run beside a normal launcher
            catch (AbandonedMutexException) { owned = true; }
            if (!owned)
            {
                try { using (var ev = EventWaitHandle.OpenExisting(ActivateName)) ev.Set(); } catch (Exception) { }
                return 0;
            }

            Log.Info("Launcher " + AppPaths.Release + " starting (" + AppPaths.ExePath + ")");
            var app = new Application { ShutdownMode = ShutdownMode.OnMainWindowClose };
            app.DispatcherUnhandledException += (s, e) =>
            {
                Log.Error("Unhandled", e.Exception);
                MessageBox.Show("Something went wrong in the launcher:\n\n" + e.Exception.Message + "\n\nDetails are in " + AppPaths.LogFile,
                    "Black Mesa VR launcher", MessageBoxButton.OK, MessageBoxImage.Warning);
                e.Handled = true;
            };
            AppDomain.CurrentDomain.UnhandledException += (s, e) => Log.Error("Fatal", e.ExceptionObject as Exception);
            TaskScheduler.UnobservedTaskException += (s, e) => { Log.Error("Task", e.Exception); e.SetObserved(); };

            // Awaits started before app.Run() (pages shown in the window's constructor) must come back to the UI thread.
            SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext(app.Dispatcher));
            Snapping = snap != null;
            State = new AppState();
            GameUi.Load(State.Mod?.GameDir, State.Sessions);
            Sfx.Enabled = State.Prefs.MenuSounds;
            Sfx.Volume = (float)State.Prefs.MenuVolume;
            Ui.Load(app);
            var win = new MainWindow(State, page);
            app.MainWindow = win;

            if (snap == null)   // a second start brings this window to the front (not a dev render's)
            {
                var activate = new EventWaitHandle(false, EventResetMode.AutoReset, ActivateName);
                var waiter = new Thread(() =>
                {
                    while (activate.WaitOne())
                        win.Dispatcher.BeginInvoke(new Action(win.BringToFront));
                }) { IsBackground = true, Name = "activate" };
                waiter.Start();
            }

            if (snap != null) win.Loaded += async (s, e) => { if (showcase) await win.ShowcaseAsync(snap); else await win.SnapAsync(snap); };
            win.Show();
            int code = app.Run();
            State.Dispose();
            try { single.ReleaseMutex(); } catch (Exception) { }
            Log.Info("Launcher closed");
            return code;
        }
    }
}
