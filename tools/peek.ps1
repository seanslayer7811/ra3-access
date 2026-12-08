# Reads dwords from the running game for exploring APT structures.
# usage: peek.ps1 ADDRHEX [COUNT]   (prints COUNT dwords, default 32)
param([string]$Addr, [int]$Count = 32)
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class Mem {
  [DllImport("kernel32")] public static extern IntPtr OpenProcess(int a, bool i, int pid);
  [DllImport("kernel32")] public static extern bool ReadProcessMemory(IntPtr h, IntPtr a, byte[] b, int n, out int r);
}
"@ -ErrorAction SilentlyContinue
$p = Get-Process | ? { $_.ProcessName -match '^ra3_1\.\d+\.game$' } | Select -First 1
if (-not $p) { throw "game not running" }
$h = [Mem]::OpenProcess(0x10, $false, $p.Id)
$a = [Convert]::ToInt64($Addr, 16); $buf = New-Object byte[] ($Count * 4); $r = 0
if (-not [Mem]::ReadProcessMemory($h, [IntPtr]$a, $buf, $buf.Length, [ref]$r)) { throw "read failed" }
for ($i = 0; $i -lt $Count; $i += 8) {
  $line = "{0:X8}+{1:X3}:" -f $a, ($i * 4)
  for ($j = $i; $j -lt [Math]::Min($i + 8, $Count); $j++) { $line += " {0:X8}" -f [BitConverter]::ToUInt32($buf, $j * 4) }
  $line
}
