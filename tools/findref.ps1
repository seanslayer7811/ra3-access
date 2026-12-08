# Finds every dword equal to VALUE in the game's committed private memory.
# usage: findref.ps1 VALUEHEX [MAX]   prints the addresses
param([string]$Value, [int]$Max = 50)
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices; using System.Collections.Generic;
public static class Scan {
  [StructLayout(LayoutKind.Sequential)] public struct MBI { public IntPtr Base, AllocBase; public uint AllocProt; public IntPtr Size; public uint State, Protect, Type; }
  [DllImport("kernel32")] static extern IntPtr OpenProcess(int a, bool i, int pid);
  [DllImport("kernel32")] static extern bool ReadProcessMemory(IntPtr h, IntPtr a, byte[] b, IntPtr n, out IntPtr r);
  [DllImport("kernel32")] static extern IntPtr VirtualQueryEx(IntPtr h, IntPtr a, out MBI m, IntPtr n);
  public static List<long> Find(int pid, uint v, int max) {
    var res = new List<long>(); IntPtr h = OpenProcess(0x410, false, pid); long a = 0x10000;
    while (a < 0x7FFF0000 && res.Count < max) {
      MBI m; if (VirtualQueryEx(h, (IntPtr)a, out m, (IntPtr)Marshal.SizeOf(typeof(MBI))) == IntPtr.Zero) break;
      long size = (long)m.Size;
      if (m.State == 0x1000 && (m.Protect & 0xEE) != 0 && (m.Protect & 0x100) == 0) {
        const long chunk = 0x100000; var buf = new byte[chunk];
        for (long o = 0; o < size && res.Count < max; o += chunk) {
          long n = Math.Min(chunk, size - o); IntPtr r;
          if (!ReadProcessMemory(h, (IntPtr)((long)m.Base + o), buf, (IntPtr)n, out r)) continue;
          for (int i = 0; i + 4 <= (int)r; i += 4) if (BitConverter.ToUInt32(buf, i) == v) { res.Add((long)m.Base + o + i); if (res.Count >= max) break; }
        }
      }
      a = (long)m.Base + size;
    }
    return res;
  }
}
"@ -ErrorAction SilentlyContinue
$p = Get-Process | ? { $_.ProcessName -match '^ra3_1\.\d+\.game$' } | Select -First 1
[Scan]::Find($p.Id, [Convert]::ToUInt32($Value, 16), $Max) | % { "{0:X8}" -f $_ }
