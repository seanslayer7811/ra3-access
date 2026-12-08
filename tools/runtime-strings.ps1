# Lists the game's runtime UI strings (code = value), optionally filtered by a regex.
# usage: runtime-strings.ps1 [-Filter regex] [-Global CF5204]
param([string]$Filter = '.', [string]$Global = 'CF5204')
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices; using System.Text;
public static class RS {
  [DllImport("kernel32")] static extern IntPtr OpenProcess(int a, bool i, int pid);
  [DllImport("kernel32")] static extern bool ReadProcessMemory(IntPtr h, IntPtr a, byte[] b, int n, out int r);
  static IntPtr h;
  static uint D(uint a) { var b = new byte[4]; int r; return ReadProcessMemory(h, (IntPtr)a, b, 4, out r) ? BitConverter.ToUInt32(b, 0) : 0; }
  static string S(uint p, bool wide) {
    if (p == 0) return ""; var hb = new byte[2]; int r; if (!ReadProcessMemory(h, (IntPtr)(p - 4), hb, 2, out r)) return "";
    int len = BitConverter.ToUInt16(hb, 0); if (len == 0 || len > 2000) return "";
    var b = new byte[wide ? len * 2 : len]; if (!ReadProcessMemory(h, (IntPtr)p, b, b.Length, out r)) return "";
    return wide ? Encoding.Unicode.GetString(b) : Encoding.ASCII.GetString(b);
  }
  public static string[] All(int pid, uint global) {
    h = OpenProcess(0x10, false, pid); uint mgr = D(global), buckets = D(mgr + 0xA4 + 4), n = D(mgr + 0xA4 + 8);
    var res = new System.Collections.Generic.List<string>();
    for (uint i = 0; i < n && n < 100000; i++) for (uint node = D(buckets + i * 4), g = 0; node != 0 && g < 1000; node = D(node + 0x24), g++)
      res.Add(S(D(node + 0x18), false) + " = " + S(D(node + 0x1C), true));
    return res.ToArray();
  }
}
"@ -ErrorAction SilentlyContinue
$p = Get-Process | ? { $_.ProcessName -match '^ra3_1\.\d+\.game$' } | Select -First 1
[RS]::All($p.Id, [Convert]::ToUInt32($Global, 16)) | ? { $_ -match $Filter } | Sort-Object
