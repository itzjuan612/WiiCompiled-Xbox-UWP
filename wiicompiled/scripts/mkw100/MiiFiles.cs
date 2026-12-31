// Reads Wii Miis and puts one into a Wii Mii database (RFL_DB.dat). Used by my-mii.ps1, which compiles
// it with Windows' own C# compiler: C# 5 only, no packages.
//
// RFL_DB.dat: "RNOD", 100 places of 74 bytes from 0x4, 0x80 at 0x1CEC, "RNHD" + FFFFFFFF at 0x1D00,
// CRC-16 (0x1021, start 0) over the first 0x1F1DE bytes behind them; 779,968 bytes in all. A place whose
// Mii ID (0x18-0x1B) is 0 is empty. Mii files are untrusted: Problem() has the limits the game's own
// Mii library checks, as Problem() in runtime/src/hle/mii_racers.cpp. Keep the two alike.
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace Mkw100
{
    public sealed class Mii
    {
        public byte[] Raw;
        public string Name;
        public string Creator;
        public int Colour;
        public bool Girl;
        public int Height;
        public int Weight;
        public string Source;   // the file it came from
        public override string ToString() { return Name; }
    }

    public static class MiiFiles
    {
        public const int RawSize = 74, StoreSize = 76, Places = 100;
        public const int DatabaseSize = 779968, ChecksumAt = 0x1F1DE;
        const long MaxDatabaseSize = 4 << 20;

        public static readonly string[] Colours = {
            "Red", "Orange", "Yellow", "Light green", "Green", "Blue", "Light blue", "Pink", "Purple", "Brown", "White", "Black" };

        public static int Checksum(byte[] data, int size)
        {
            int crc = 0;
            for (int i = 0; i < size; ++i)
            {
                crc ^= data[i] << 8;
                for (int bit = 0; bit < 8; ++bit) crc = (crc & 0x8000) != 0 ? (crc << 1 ^ 0x1021) & 0xFFFF : crc << 1;
            }
            return crc & 0xFFFF;
        }

        static int U16(byte[] d, int at) { return d[at] << 8 | d[at + 1]; }
        static int Bits(byte[] d, int at, int shift, int count) { return U16(d, at) >> shift & ((1 << count) - 1); }

        // What is wrong with a Mii, or null.
        public static string Problem(byte[] d)
        {
            if (Bits(d, 0x00, 15, 1) != 0) return "marked invalid";
            int month = Bits(d, 0x00, 10, 4), day = Bits(d, 0x00, 5, 5);
            int[] days = { 0, 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
            if (month > 12 || (month == 0) != (day == 0) || (month != 0 && day > days[month])) return "birthday";
            if (Bits(d, 0x00, 1, 4) > 11) return "favourite colour";
            if (U16(d, 0x02) == 0) return "no name";
            if (d[0x16] >= 0x80 || d[0x17] >= 0x80) return "height or weight";
            if (Empty(d, 0)) return "no Mii ID";
            if (Bits(d, 0x20, 13, 3) > 7 || Bits(d, 0x20, 10, 3) > 5 || Bits(d, 0x20, 6, 4) > 11) return "face";
            if ((d[0x18] & 0x80) == 0 && Bits(d, 0x20, 2, 1) == 0) return "special Mii that may mingle";
            if (Bits(d, 0x22, 9, 7) > 71) return "hair";
            if (Bits(d, 0x24, 11, 5) > 23 || Bits(d, 0x24, 6, 5) > 11) return "eyebrows";
            if (Bits(d, 0x26, 9, 4) > 8 || Bits(d, 0x26, 4, 5) < 3 || Bits(d, 0x26, 4, 5) > 18 || Bits(d, 0x26, 0, 4) > 12) return "eyebrows";
            if (Bits(d, 0x28, 10, 6) > 47 || Bits(d, 0x28, 5, 5) > 7 || Bits(d, 0x28, 0, 5) > 18) return "eyes";
            if (Bits(d, 0x2A, 13, 3) > 5 || Bits(d, 0x2A, 9, 4) > 7 || Bits(d, 0x2A, 5, 4) > 12) return "eyes";
            if (Bits(d, 0x2C, 12, 4) > 11 || Bits(d, 0x2C, 8, 4) > 8 || Bits(d, 0x2C, 3, 5) > 18) return "nose";
            if (Bits(d, 0x2E, 11, 5) > 23 || Bits(d, 0x2E, 9, 2) > 2 || Bits(d, 0x2E, 5, 4) > 8 || Bits(d, 0x2E, 0, 5) > 18) return "mouth";
            if (Bits(d, 0x30, 12, 4) > 8 || Bits(d, 0x30, 9, 3) > 5 || Bits(d, 0x30, 5, 4) > 7 || Bits(d, 0x30, 0, 5) > 20) return "glasses";
            if (Bits(d, 0x32, 9, 3) > 7 || Bits(d, 0x32, 5, 4) > 8 || Bits(d, 0x32, 0, 5) > 16) return "moustache";
            if (Bits(d, 0x34, 11, 4) > 8 || Bits(d, 0x34, 6, 5) > 30 || Bits(d, 0x34, 1, 5) > 16) return "mole";
            return null;
        }

        static bool Empty(byte[] d, int at) { return d[at + 0x18] == 0 && d[at + 0x19] == 0 && d[at + 0x1A] == 0 && d[at + 0x1B] == 0; }

        static string Text(byte[] d, int at)
        {
            var text = new StringBuilder();
            for (int i = 0; i < 10; ++i)
            {
                char c = (char)U16(d, at + 2 * i);
                if (c == 0) break;
                text.Append(char.IsControl(c) || char.IsSurrogate(c) ? '?' : c);
            }
            return text.ToString();
        }

        static Mii Make(byte[] raw, string source)
        {
            return new Mii {
                Raw = raw, Source = source, Name = Text(raw, 0x02), Creator = Text(raw, 0x36), Colour = Bits(raw, 0x00, 1, 4),
                Girl = Bits(raw, 0x00, 14, 1) != 0, Height = raw[0x16], Weight = raw[0x17] };
        }

        static byte[] Slice(byte[] data, int at, int size)
        {
            var part = new byte[size];
            Buffer.BlockCopy(data, at, part, 0, size);
            return part;
        }

        static byte[] ReadShared(string path, long most)
        {
            using (var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            {
                if (file.Length > most) throw new InvalidDataException("This is not a Wii Mii file: it is too big.");
                var data = new byte[file.Length];
                int got = 0;
                while (got < data.Length)
                {
                    int n = file.Read(data, got, data.Length - got);
                    if (n == 0) throw new InvalidDataException("The file is cut short.");
                    got += n;
                }
                return data;
            }
        }

        static bool IsDatabase(byte[] d)
        {
            return d.Length >= 4 + Places * RawSize && d[0] == 'R' && d[1] == 'N' && d[2] == 'O' && d[3] == 'D';
        }

        // The good Miis of a file: a Mii file of 74 or 76 bytes, or a database. Only reads.
        public static List<Mii> Read(string path)
        {
            byte[] data = ReadShared(path, MaxDatabaseSize);
            var miis = new List<Mii>();
            if (data.Length == RawSize || data.Length == StoreSize)
            {
                if (data.Length == StoreSize && Checksum(data, StoreSize) != 0)
                    throw new InvalidDataException("This Mii file is damaged (its checksum is wrong).");
                byte[] raw = Slice(data, 0, RawSize);
                string problem = Problem(raw);
                if (problem != null) throw new InvalidDataException("This is not a valid Wii Mii (" + problem + ").");
                miis.Add(Make(raw, path));
                return miis;
            }
            if (IsDatabase(data))
            {
                for (int i = 0; i < Places; ++i)
                {
                    int at = 4 + i * RawSize;
                    if (Empty(data, at)) continue;
                    byte[] raw = Slice(data, at, RawSize);
                    if (Problem(raw) == null) miis.Add(Make(raw, path));
                }
                return miis;
            }
            int size = data.Length;
            if (size == 92 || size == 96 || size == 72 || size == 88 || size == 48 || size == 68)
                throw new InvalidDataException("This looks like a 3DS, Wii U or Switch Mii. The game only knows Wii Miis.");
            throw new InvalidDataException("This is not a Wii Mii file (74 or 76 bytes) and not an RFL_DB.dat.");
        }

        public static byte[] NewDatabase()
        {
            var data = new byte[DatabaseSize];
            data[0] = (byte)'R'; data[1] = (byte)'N'; data[2] = (byte)'O'; data[3] = (byte)'D';
            data[0x1CEC] = 0x80;
            data[0x1D00] = (byte)'R'; data[0x1D01] = (byte)'N'; data[0x1D02] = (byte)'H'; data[0x1D03] = (byte)'D';
            for (int i = 0x1D04; i < 0x1D08; ++i) data[i] = 0xFF;
            Seal(data);
            return data;
        }

        static void Seal(byte[] data)
        {
            int crc = Checksum(data, ChecksumAt);
            data[ChecksumAt] = (byte)(crc >> 8);
            data[ChecksumAt + 1] = (byte)crc;
        }

        // A copy of the database (null: a new one) with the Mii in it. A Mii with the same ID is replaced,
        // so a changed Mii doesn't come twice. All others stay.
        public static byte[] With(byte[] database, Mii mii)
        {
            string problem = Problem(mii.Raw);
            if (problem != null) throw new InvalidDataException("This is not a valid Wii Mii (" + problem + ").");
            byte[] data = database == null ? NewDatabase() : (byte[])database.Clone();
            if (data.Length != DatabaseSize || !IsDatabase(data) || Checksum(data, ChecksumAt) != U16(data, ChecksumAt))
                throw new InvalidDataException("The game's own Mii database is damaged. It was not changed.");
            int place = -1;
            for (int i = 0; i < Places && place < 0; ++i)
            {
                int at = 4 + i * RawSize;
                bool same = !Empty(data, at);
                for (int k = 0x18; k < 0x20 && same; ++k) same = data[at + k] == mii.Raw[k];
                if (same) place = at;
            }
            for (int i = 0; i < Places && place < 0; ++i)
                if (Empty(data, 4 + i * RawSize)) place = 4 + i * RawSize;
            if (place < 0) throw new InvalidDataException("The game already has 100 Miis, the most it can hold.");
            Buffer.BlockCopy(mii.Raw, 0, data, place, RawSize);
            Seal(data);
            return data;
        }

        // Writes the Mii into the database file. The old file stays beside it as RFL_DB.dat.bak.
        public static void Import(string databasePath, Mii mii)
        {
            byte[] old = File.Exists(databasePath) ? ReadShared(databasePath, MaxDatabaseSize) : null;
            byte[] data = With(old, mii);
            Directory.CreateDirectory(Path.GetDirectoryName(databasePath));
            string fresh = databasePath + ".new";
            File.WriteAllBytes(fresh, data);
            if (old == null) File.Move(fresh, databasePath);
            else File.Replace(fresh, databasePath, databasePath + ".bak");
        }
    }
}
