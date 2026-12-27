# Shared Windows PE post-processing helpers (zero external tools required).
# - Set-PeIconResource: embeds all images from an .ico file as Win32 RT_ICON + RT_GROUP_ICON #1.
# - Set-PeGuiSubsystem: switches PE32/PE32+ Subsystem from CUI (3) to GUI (2) so no CMD window appears.

function Set-PeIconResource {
    param(
        [Parameter(Mandatory = $true)][string]$ExePath,
        [Parameter(Mandatory = $true)][string]$IcoPath
    )
    if (-not (Test-Path $ExePath) -or -not (Test-Path $IcoPath)) { return }

    if (-not ("SpatterShotPeIconUpdater" -as [type])) {
        Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Runtime.InteropServices;

public static class SpatterShotPeIconUpdater {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr BeginUpdateResource(string pFileName, [MarshalAs(UnmanagedType.Bool)] bool bDeleteExistingResources);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool UpdateResource(IntPtr hUpdate, IntPtr lpType, IntPtr lpName, ushort wLanguage, byte[] lpData, uint cbData);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool EndUpdateResource(IntPtr hUpdate, [MarshalAs(UnmanagedType.Bool)] bool fDiscard);

    private static readonly IntPtr RT_ICON = new IntPtr(3);
    private static readonly IntPtr RT_GROUP_ICON = new IntPtr(14);

    public static void EmbedIcon(string exePath, string icoPath) {
        byte[] ico = File.ReadAllBytes(icoPath);
        if (ico.Length < 6) throw new InvalidDataException("ICO file too small.");
        ushort reserved = BitConverter.ToUInt16(ico, 0);
        ushort type = BitConverter.ToUInt16(ico, 2);
        ushort count = BitConverter.ToUInt16(ico, 4);
        if (reserved != 0 || type != 1 || count == 0) {
            throw new InvalidDataException("Invalid ICO header.");
        }
        int dirEnd = 6 + count * 16;
        if (dirEnd > ico.Length) throw new InvalidDataException("Truncated ICO directory.");

        IntPtr hUpdate = BeginUpdateResource(exePath, false);
        if (hUpdate == IntPtr.Zero) {
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "BeginUpdateResource failed.");
        }

        bool ok = false;
        try {
            byte[] grp = new byte[6 + count * 14];
            Buffer.BlockCopy(ico, 0, grp, 0, 6);

            for (ushort i = 0; i < count; i++) {
                int entryOff = 6 + i * 16;
                int grpOff = 6 + i * 14;
                // Copy first 12 bytes (width, height, colorCount, reserved, planes, bitCount, bytesInRes)
                Buffer.BlockCopy(ico, entryOff, grp, grpOff, 12);
                ushort iconId = (ushort)(i + 1);
                grp[grpOff + 12] = (byte)(iconId & 0xFF);
                grp[grpOff + 13] = (byte)((iconId >> 8) & 0xFF);

                uint imgSize = BitConverter.ToUInt32(ico, entryOff + 8);
                uint imgOffset = BitConverter.ToUInt32(ico, entryOff + 12);
                if ((ulong)imgOffset + (ulong)imgSize > (ulong)ico.Length) {
                    throw new InvalidDataException("Truncated ICO image data.");
                }
                byte[] imgData = new byte[imgSize];
                Buffer.BlockCopy(ico, (int)imgOffset, imgData, 0, (int)imgSize);

                if (!UpdateResource(hUpdate, RT_ICON, new IntPtr(iconId), 0, imgData, imgSize)) {
                    throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "UpdateResource(RT_ICON) failed.");
                }
            }

            if (!UpdateResource(hUpdate, RT_GROUP_ICON, new IntPtr(1), 0, grp, (uint)grp.Length)) {
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "UpdateResource(RT_GROUP_ICON) failed.");
            }
            ok = true;
        } finally {
            if (!EndUpdateResource(hUpdate, !ok)) {
                if (ok) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "EndUpdateResource failed.");
            }
        }
    }
}
"@
    }

    [SpatterShotPeIconUpdater]::EmbedIcon($ExePath, $IcoPath)
    Write-Host "    Embedded application icon ($IcoPath): $ExePath" -ForegroundColor Green
}

function Set-PeGuiSubsystem {
    param([string]$ExePath)
    if (-not (Test-Path $ExePath)) { return }
    $bytes = [System.IO.File]::ReadAllBytes($ExePath)
    if ($bytes.Length -lt 0x40) { return }
    if ($bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) { return }
    $peOff = [System.BitConverter]::ToUInt32($bytes, 0x3C)
    if ($peOff + 0x5C -ge $bytes.Length) { return }
    if ($bytes[$peOff] -ne 0x50 -or $bytes[$peOff + 1] -ne 0x45 -or $bytes[$peOff + 2] -ne 0 -or $bytes[$peOff + 3] -ne 0) { return }
    $optOff = $peOff + 24
    $magic = [System.BitConverter]::ToUInt16($bytes, $optOff)
    if ($magic -ne 0x010B -and $magic -ne 0x020B) { return }
    $subOff = $optOff + 68
    $sub = [System.BitConverter]::ToUInt16($bytes, $subOff)
    if ($sub -eq 3) {
        $bytes[$subOff] = 2
        $bytes[$subOff + 1] = 0
        $chkOff = $optOff + 64
        $bytes[$chkOff] = 0; $bytes[$chkOff + 1] = 0; $bytes[$chkOff + 2] = 0; $bytes[$chkOff + 3] = 0
        [System.IO.File]::WriteAllBytes($ExePath, $bytes)
        Write-Host "    Patched PE subsystem to GUI (no console window): $ExePath" -ForegroundColor Green
    }
}
