using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using BMVR.Launcher.Core;

namespace BMVR.Launcher.UI.Pages
{
    /// <summary>SUPPORT: one zip with what the developers need for a bug report (personal names and IDs taken out), the GitHub link, three launcher options.</summary>
    public sealed class SupportPage : PageBase
    {
        private readonly OptionsList list = new OptionsList { MaxWidth = 780 };
        private List<ReportItem> report;
        private bool exporting;

        public SupportPage(AppState state) : base(state)
        {
            RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            RowDefinitions.Add(new RowDefinition());
            Children.Add(new PageHeader("Support").At(0));
            list.Margin = new Thickness(0, G.P(24), 0, 0);
            Children.Add(list.At(1));
        }

        public override IEnumerable<FooterHint> Hints => new[]
        {
            new FooterHint("Nothing is uploaded"),
            new FooterHint("Export report", "F5", Export),
        };

        public override bool OnKey(Key k) => list.Key(k);

        public override void OnShown()
        {
            report = ReportBuilder.Collect(State.Mod, State.Sessions);
            list.Clear();
            list.Separator("Bug report");
            list.AddElement(Ui.Para("Something went wrong? Export a report, open a GitHub issue, say what happened and on which map, and drag the zip in. "
                + "It holds the logs and your settings; your Windows user name, computer name and Steam IDs are taken out.", Ui.Text, 13).M(2, 0, 0, G.P(16)));
            list.Add(Opt.Action("Export report", "Save zip to Desktop", Export, "Writes BMVR-report-<date>.zip to your Desktop."));
            list.Add(Opt.Action("Report an issue", "Open GitHub", () => FileUtil.OpenUrl(ReleaseFeed.IssuesUrl), ReleaseFeed.IssuesUrl));

            list.Separator("Launcher");
            list.Add(Opt.Toggle("Check for updates at start", State.Prefs.CheckOnStart, v => Save(() => State.Prefs.CheckOnStart = v), "Look for a new release on GitHub each time the launcher opens."));
            list.Add(Opt.Toggle("Minimise when the game starts", State.Prefs.CloseOnLaunch, v => Save(() => State.Prefs.CloseOnLaunch = v)));
            list.Add(Opt.Toggle("Menu sounds", State.Prefs.MenuSounds, v => Save(() => { State.Prefs.MenuSounds = v; Sfx.Enabled = v; Win?.RefreshSoundButton(); }),
                "Black Mesa's own hover and click sounds."));
        }

        private void Save(Action a) { a(); State.Prefs.Save(); }

        private async void Export()
        {
            if (report == null || exporting) return;
            exporting = true;
            var desktop = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
            var name = "BMVR-report-" + DateTime.Now.ToString("yyyyMMdd-HHmm") + ".zip";
            var target = Path.Combine(Directory.Exists(desktop) ? desktop : AppPaths.Reports, name);
            var chosen = report.ToList();
            var mod = State.Mod;
            try
            {
                await Task.Run(() => ReportBuilder.Build(chosen, target));
                try { File.Copy(target, Path.Combine(AppPaths.Reports, name), true); } catch (Exception) { }
                var summary = Summary(mod);
                var body = Ui.Stack(
                    Ui.Para("Saved to " + target + ".", Ui.Text, 14),
                    Ui.Para("Open a GitHub issue, describe what happened and drag the zip into it. The middle button copies a short summary of your setup for the issue text.", Ui.Text, 14).M(0, 10, 0, 0));
                int r = await Win.Dialog("Report ready", body, "Show the zip", "Copy summary + open GitHub", "Close");
                if (r == 0) FileUtil.OpenInExplorer(target);
                else if (r == 1)
                {
                    try { Clipboard.SetText(summary); } catch (Exception) { }
                    FileUtil.OpenUrl(ReleaseFeed.IssuesUrl + "/new");
                    FileUtil.OpenInExplorer(target);
                }
            }
            catch (Exception e)
            {
                Log.Error("report", e);
                await Win.Dialog("Could not write the report", e.Message, "OK");
            }
            finally { exporting = false; }
        }

        private string Summary(ModInstall mod)
        {
            var s = State.Sessions.FirstOrDefault();
            var rt = OpenXr.Active();
            var lines = new List<string>
            {
                "**Mod:** " + (State.InstalledRelease ?? "not installed") + (mod != null ? ", game build " + Steam.GameBuild(mod.GameDir) : ""),
                "**Runtime:** " + (rt?.Name ?? "none") + (s?.Controller != null ? ", controller " + s.Controller + " (" + s.HeadsetSystem + ")" : ""),
                "**Windows:** " + ReportBuilder.OsName(),
            };
            if (s != null && s.HasPerf) lines.Add($"**Last session:** {s.Game}, {s.VrTime.TotalMinutes:0} min, on time {s.OnTimePct:0.0} % at {s.Hz} Hz, p95 {s.P95:0.0} ms, eye {s.EyeSize}");
            lines.Add("");
            lines.Add("**What happened:** ");
            lines.Add("**Map / where:** ");
            lines.Add("**Steps to get there:** ");
            return string.Join("\r\n", lines);
        }
    }
}
