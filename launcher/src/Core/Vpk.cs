using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace BMVR.Launcher.Core
{
    /// <summary>
    /// Reads files out of a Valve pack (x_dir.vpk plus x_000.vpk …), version 1 or 2. Same format as tools/vpk.py.
    /// Used to take the menu's fonts, logo and sounds from the player's own game, so the launcher ships none of them.
    /// </summary>
    public sealed class Vpk
    {
        private struct Entry { public ushort Archive; public uint Offset, Length; public byte[] Preload; }

        private readonly string dirPath;
        private readonly Dictionary<string, Entry> entries = new Dictionary<string, Entry>(StringComparer.OrdinalIgnoreCase);
        private readonly long dataStart;   // where archive 0x7fff (data inside the _dir file) begins

        public Vpk(string dirVpk)
        {
            dirPath = dirVpk;
            using (var f = new BinaryReader(File.OpenRead(dirVpk)))
            {
                if (f.ReadUInt32() != 0x55aa1234) throw new InvalidDataException("not a VPK: " + dirVpk);
                uint ver = f.ReadUInt32();
                uint tree = f.ReadUInt32();
                int header = ver == 2 ? 28 : 12;
                f.BaseStream.Position = header;
                var treeBytes = f.ReadBytes((int)tree);
                dataStart = header + tree;
                int p = 0;
                string Str()
                {
                    int e = Array.IndexOf(treeBytes, (byte)0, p);
                    if (e < 0) throw new InvalidDataException("VPK tree cut short");
                    var s = Encoding.GetEncoding(28591).GetString(treeBytes, p, e - p);
                    p = e + 1;
                    return s;
                }
                while (true)
                {
                    var ext = Str();
                    if (ext.Length == 0) break;
                    while (true)
                    {
                        var path = Str();
                        if (path.Length == 0) break;
                        while (true)
                        {
                            var name = Str();
                            if (name.Length == 0) break;
                            var e = new Entry();
                            ushort pre = BitConverter.ToUInt16(treeBytes, p + 4);
                            e.Archive = BitConverter.ToUInt16(treeBytes, p + 6);
                            e.Offset = BitConverter.ToUInt32(treeBytes, p + 8);
                            e.Length = BitConverter.ToUInt32(treeBytes, p + 12);
                            p += 18;
                            e.Preload = new byte[pre];
                            Array.Copy(treeBytes, p, e.Preload, 0, pre);
                            p += pre;
                            entries[(path.Trim().Length > 0 ? path + "/" : "") + name + "." + ext] = e;
                        }
                    }
                }
            }
        }

        public bool Has(string name) => entries.ContainsKey(name);

        public byte[] Read(string name)
        {
            if (!entries.TryGetValue(name, out var e)) return null;
            var data = new byte[e.Preload.Length + e.Length];
            Array.Copy(e.Preload, data, e.Preload.Length);
            if (e.Length > 0)
            {
                string file = e.Archive == 0x7fff ? dirPath : dirPath.Replace("_dir.vpk", "_" + e.Archive.ToString("000") + ".vpk");
                long at = e.Archive == 0x7fff ? dataStart + e.Offset : e.Offset;
                using (var f = File.OpenRead(file))
                {
                    f.Position = at;
                    int got = 0;
                    while (got < e.Length)
                    {
                        int n = f.Read(data, e.Preload.Length + got, (int)e.Length - got);
                        if (n <= 0) throw new EndOfStreamException(name + " cut short in " + Path.GetFileName(file));
                        got += n;
                    }
                }
            }
            return data;
        }
    }
}
