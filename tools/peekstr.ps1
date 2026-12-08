# Shows memory at ADDR as hex, ASCII and UTF-16 (for exploring game strings).
param([string]$Addr, [int]$Bytes = 64)
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class Mem2 {
  [DllImport("kernel32")] public static extern IntPtr OpenProcess(int a, bool i, int pid);
  [DllImport("kernel32")] public static extern bool ReadProcessMemory(IntPtr h, IntPtr a, byte[] b, int n, out int r);
}
"@ -ErrorAction SilentlyContinue
$p = Get-Process | ? { $_.ProcessName -match '^ra3_1\.\d+\.game$' } | Select -First 1
$h = [Mem2]::OpenProcess(0x10, $false, $p.Id)
$a = [Convert]::ToInt64($Addr, 16); $buf = New-Object byte[] $Bytes; $r = 0
if (-not [Mem2]::ReadProcessMemory($h, [IntPtr]$a, $buf, $Bytes, [ref]$r)) { "read failed"; return }
"{0:X8} hex  : {1}" -f $a, (($buf | % { "{0:X2}" -f $_ }) -join ' ')
"         ascii: " + (-join ($buf | % { if ($_ -ge 32 -and $_ -lt 127) { [char]$_ } else { '.' } }))
"         utf16: " + ([Text.Encoding]::Unicode.GetString($buf) -replace '[\x00-\x1f]', '.')
