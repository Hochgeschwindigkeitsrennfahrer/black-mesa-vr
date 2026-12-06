using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using System.Text.RegularExpressions;

namespace BMVR.Launcher.Core
{
    public enum CheckState { Ok, Info, Warn, Fail }

    /// <summary>One line of the PLAY page's "before you launch" list.</summary>
    public sealed class Check
    {
        public string Title, Detail, Action;   // Action: an id the PLAY page turns into a button (see Preflight.*)
        public CheckState State;
    }

    /// <summary>What has to be right before Black Mesa starts in VR, read without touching anything.</summary>
    public static class Preflight
    {
        public const string Recommended = "-heapsize 524288 -processheap -high -novid -windowed -enabledxvk";
        public const string ActLocate = "locate", ActInstall = "install", ActRepair = "repair", ActCopyOptions = "copy-options",
                            ActOpenXr = "openxr", ActStartSteam = "start-steam";

        public static List<Check> Run(ModInstall mod)
        {
            var list = new List<Check>();
            if (mod == null)
            {
                list.Add(new Check { State = CheckState.Fail, Title = "Black Mesa not found", Detail = "Point the launcher at the folder that holds bms.exe.", Action = ActLocate });
                return list;
            }
            list.Add(new Check { State = CheckState.Ok, Title = "Black Mesa", Detail = mod.GameDir + Build(mod) });

            var release = mod.InstalledRelease();
            if (!mod.DllPresent || release == null)
                list.Add(new Check { State = CheckState.Fail, Title = "Black Mesa VR is not installed", Detail = mod.DllPresent ? "d3d9.dll next to bms.exe is not the mod's DLL." : "No d3d9.dll next to bms.exe.", Action = ActInstall });
            else if (!mod.HasVrFolder)
                list.Add(new Check { State = CheckState.Fail, Title = "VR folder incomplete", Detail = "VR\\openxr_helper64 is missing: reinstall the release.", Action = ActInstall });
            else
                list.Add(new Check { State = CheckState.Ok, Title = "Black Mesa VR " + release, Detail = "Installed" });

            if (release != null)
            {
                var copies = mod.Copies();
                if (ModInstall.CopiesMatch(copies))
                    list.Add(new Check { State = CheckState.Ok, Title = "Mod DLL in all three places", Detail = "Game folder, bin and bin\\thirdparty\\dxvk-windows-x86 hold the same file." });
                else
                {
                    var bad = copies.Skip(1).Where(c => !c.Exists || c.Sha256 != copies[0].Sha256).Select(c => c.RelPath + (c.Exists ? " (different version)" : " (missing)"));
                    list.Add(new Check { State = CheckState.Warn, Title = "Mod DLL copies differ", Detail = string.Join(", ", bad) + ". The game may load an old copy, depending on its video menu.", Action = ActRepair });
                }
            }

            var opts = Steam.UserLaunchOptions().OrderByDescending(o => o.Modified).FirstOrDefault();
            if (opts == null)
                list.Add(new Check { State = CheckState.Info, Title = "Launch options not readable", Detail = "Make sure Black Mesa's launch options contain -enabledxvk.", Action = ActCopyOptions });
            else if (!HasFlag(opts.Options, "-enabledxvk"))
                list.Add(new Check { State = CheckState.Fail, Title = "Launch option -enabledxvk missing", Detail = "Steam → Black Mesa → Properties → Launch Options. Without it the game may not load the mod.", Action = ActCopyOptions });
            else
                list.Add(new Check { State = CheckState.Ok, Title = "Launch options", Detail = opts.Options.Trim() });

            var rt = OpenXr.Active();
            if (rt == null)
                list.Add(new Check { State = CheckState.Fail, Title = "No OpenXR runtime set", Detail = "Set one in SteamVR, the Meta app or Virtual Desktop (VDXR).", Action = ActOpenXr });
            else if (!rt.ManifestExists)
                list.Add(new Check { State = CheckState.Fail, Title = "OpenXR runtime missing", Detail = rt.Name + ": " + rt.ManifestPath + " no longer exists. Pick the runtime again in its app.", Action = ActOpenXr });
            else
                list.Add(new Check { State = CheckState.Ok, Title = "OpenXR runtime: " + rt.Name, Detail = "Start it (and connect the headset) before the game." });

            if (!Steam.IsRunning)
                list.Add(new Check { State = CheckState.Info, Title = "Steam is not running", Detail = "Launching starts it.", Action = ActStartSteam });
            return list;
        }

        private static string Build(ModInstall mod)
        {
            var b = Steam.GameBuild(mod.GameDir);
            return string.IsNullOrEmpty(b) ? "" : "  ·  game build " + b;
        }

        public static bool HasFlag(string options, string flag) =>
            Regex.IsMatch(options ?? "", @"(^|\s)" + Regex.Escape(flag) + @"(\s|$)", RegexOptions.IgnoreCase);

        /// <summary>The player's launch options with the recommended flags added that are missing (their own kept).</summary>
        public static string MergedOptions(string current)
        {
            current = (current ?? "").Trim();
            var add = new List<string>();
            var rec = Recommended.Split(' ');
            for (int i = 0; i < rec.Length; i++)
            {
                if (rec[i] == "-heapsize") { if (!HasFlag(current, "-heapsize")) add.Add("-heapsize " + rec[i + 1]); i++; continue; }
                if (!HasFlag(current, rec[i])) add.Add(rec[i]);
            }
            return (current + " " + string.Join(" ", add)).Trim();
        }
    }
}
