using System;
using System.Text;

namespace UNAudio.Native
{
    /// <summary>
    /// MD4 (RFC 1320). Unity names the files inside an AssetBundle "CAB-" + MD4(bundle name),
    /// which is how a loaded <see cref="UnityEngine.AssetBundle"/> is found in Unity's file system.
    /// </summary>
    internal static class Md4
    {
        public static string Hex(string text)
        {
            byte[] data = Encoding.UTF8.GetBytes(text);
            int padded = ((data.Length + 8) / 64 + 1) * 64;
            var msg = new byte[padded];
            Buffer.BlockCopy(data, 0, msg, 0, data.Length);
            msg[data.Length] = 0x80;
            ulong bits = (ulong)data.Length * 8;
            for (int i = 0; i < 8; i++) msg[padded - 8 + i] = (byte)(bits >> (8 * i));

            uint a = 0x67452301, b = 0xefcdab89, c = 0x98badcfe, d = 0x10325476;
            var x = new uint[16];
            for (int off = 0; off < padded; off += 64)
            {
                for (int i = 0; i < 16; i++)
                    x[i] = (uint)(msg[off + 4 * i] | (msg[off + 4 * i + 1] << 8) | (msg[off + 4 * i + 2] << 16) | (msg[off + 4 * i + 3] << 24));
                uint aa = a, bb = b, cc = c, dd = d;
                for (int i = 0; i < 16; i++)
                {
                    int s = i % 4 == 0 ? 3 : i % 4 == 1 ? 7 : i % 4 == 2 ? 11 : 19;
                    uint t = Rol(a + ((b & c) | (~b & d)) + x[i], s);
                    a = d; d = c; c = b; b = t;
                }
                for (int i = 0; i < 16; i++)
                {
                    int s = i % 4 == 0 ? 3 : i % 4 == 1 ? 5 : i % 4 == 2 ? 9 : 13;
                    uint t = Rol(a + ((b & c) | (b & d) | (c & d)) + x[(i % 4) * 4 + i / 4] + 0x5a827999, s);
                    a = d; d = c; c = b; b = t;
                }
                for (int i = 0; i < 16; i++)
                {
                    int s = i % 4 == 0 ? 3 : i % 4 == 1 ? 9 : i % 4 == 2 ? 11 : 15;
                    uint t = Rol(a + (b ^ c ^ d) + x[kRound3[i]] + 0x6ed9eba1, s);
                    a = d; d = c; c = b; b = t;
                }
                a += aa; b += bb; c += cc; d += dd;
            }

            var sb = new StringBuilder(32);
            foreach (uint w in new[] { a, b, c, d })
                for (int i = 0; i < 4; i++) sb.Append(((byte)(w >> (8 * i))).ToString("x2"));
            return sb.ToString();
        }

        static readonly int[] kRound3 = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };

        static uint Rol(uint v, int s) => (v << s) | (v >> (32 - s));
    }
}
