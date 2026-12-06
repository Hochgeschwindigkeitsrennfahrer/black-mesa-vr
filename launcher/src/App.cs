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
    /// Entry point. One launcher per Windows user: a second start brings the first window forward. After a self-update
    /// the new exe is started with "--updated-from &lt;pid&gt;" and waits for the old one to quit before it takes over.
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
            int updatedFrom = 0;
            string page = null, snap = null;
            for (int i = 0; i < args.Length; i++)
            {
                if (args[i] == "--updated-from" && i + 1 < args.Length) int.TryParse(args[++i], out updatedFrom);
                else if (args[i] == "--page" && i + 1 < args.Length) page = args[++i];
                else if (args[i] == "--snap" && i + 1 < args.Length) snap = args[++i];   // dev: render every page to PNGs, then quit
            }

            if (updatedFrom > 0)
            {
                try { using (var old = Process.GetProcessById(updatedFrom)) old.WaitForExit(15000); }
                catch (Exception) { }   // already gone
            }

            single = new Mutex(false, MutexName);
            bool owned;
            try { owned = single.WaitOne(updatedFrom > 0 ? 5000 : 0); }
            catch (AbandonedMutexException) { owned = true; }
            if (!owned)
            {
                try { using (var ev = EventWaitHandle.OpenExisting(ActivateName)) ev.Set(); } catch (Exception) { }
                return 0;
            }

            Log.Info("Launcher " + AppPaths.Release + " starting (" + AppPaths.ExePath + ")" + (updatedFrom > 0 ? ", updated from pid " + updatedFrom : ""));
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
            var win = new MainWindow(State, updatedFrom > 0 ? (page ?? "updates") : page);
            app.MainWindow = win;

            var activate = new EventWaitHandle(false, EventResetMode.AutoReset, ActivateName);
            var waiter = new Thread(() =>
            {
                while (activate.WaitOne())
                    win.Dispatcher.BeginInvoke(new Action(win.BringToFront));
            }) { IsBackground = true, Name = "activate" };
            waiter.Start();

            if (snap != null) win.Loaded += async (s, e) => await win.SnapAsync(snap);
            win.Show();
            int code = app.Run();
            State.Dispose();
            try { single.ReleaseMutex(); } catch (Exception) { }
            Log.Info("Launcher closed");
            return code;
        }

        /// <summary>Starts the (new) launcher exe and closes this one.</summary>
        public static void Restart(string exe, string page)
        {
            Log.Info("Restarting into " + exe);
            var psi = new ProcessStartInfo(exe, "--updated-from " + Process.GetCurrentProcess().Id + (page != null ? " --page " + page : ""))
            { UseShellExecute = false, WorkingDirectory = System.IO.Path.GetDirectoryName(exe) };
            try { single.ReleaseMutex(); } catch (Exception) { }
            Process.Start(psi);
            Application.Current.Shutdown();
        }
    }
}
