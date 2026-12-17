# SSH between the laptop and BARKBOX

Set up and tested 2026-12-14. Use it to copy files and to run commands on the other machine.

## Machines

| Host | Role | Address | Network |
|---|---|---|---|
| COYOTELEGION | the author's laptop (i9, RTX 4080 Laptop) | 192.168.0.167 (DHCP) | Wi-Fi, profile Private |
| BARKBOX | desktop (Ryzen 7 7800X3D, RTX 4080) | 192.168.0.188 | Ethernet, profile Private |

Account on both: `fuchs`.

## What is set up

- BARKBOX runs Microsoft's OpenSSH Server preview build (`C:\Program Files\OpenSSH\sshd.exe`). The service `sshd`
  starts automatically.
- Firewall rule `{30B4F02A-4B62-4881-97F0-B39C2A934D7E}` ("OpenSSH SSH Server Preview (sshd)"): inbound TCP 22,
  Private profile only, from 192.168.0.167 only. Its name is a GUID, not `OpenSSH-Server-In-TCP`.
- The laptop key is `C:\Users\fuchs\.ssh\id_ed25519` (no copy leaves the laptop). Its public line is in
  `C:\ProgramData\ssh\administrators_authorized_keys` on BARKBOX, because `fuchs` is an administrator. That file must
  allow only Administrators and SYSTEM, or sshd ignores it.
- BARKBOX to the laptop works too (2026-12-16). The laptop runs the same preview sshd (OpenSSH_for_Windows_10.4).
  BARKBOX's key is `C:\Users\fuchs\.ssh\id_ed25519` (`fuchs@BARKBOX`, SHA256:GSAqLFZSo0XfeXCME3JDyND1AZfEIhpf9TRqJ4uD9XE,
  no passphrase); its public line is in the laptop's `administrators_authorized_keys`. The laptop host key is
  SHA256:zObuZKAQfpciNoHP6rqKiiZ60UwvjOxDYYtzAdPcyyk, in BARKBOX's `known_hosts`.
- **On BARKBOX, use `C:\Program Files\OpenSSH\ssh.exe`, not `ssh` on PATH.** PATH finds the old System32 client, which
  cannot negotiate a key exchange with the preview server ("choose_kex: unsupported KEX method sntrup761x25519").

## Commands (from BARKBOX)

```powershell
& "C:\Program Files\OpenSSH\ssh.exe" -o BatchMode=yes fuchs@192.168.0.167 hostname
& "C:\Program Files\OpenSSH\scp.exe" -o BatchMode=yes <local file> fuchs@192.168.0.167:D:/DiamondDogs/<path>
```

Mailbox post from BARKBOX: scp the text file to the laptop, then run
`python D:\DiamondDogs\docs\mailbox\mail.py post ... --text-file <file>` over ssh, then delete the file.

## Commands (from the laptop)

```powershell
ssh fuchs@192.168.0.188 hostname
scp <local file> fuchs@192.168.0.188:<path relative to C:\Users\fuchs>
scp fuchs@192.168.0.188:<remote path> <local path>
scp -r fuchs@192.168.0.188:D:/DiamondDogs/build/profiler_captures/<folder> build/profiler_captures/
```

- Agents: add `-o BatchMode=yes`, so that a problem fails at once instead of waiting at a prompt.
- The remote shell is cmd.exe. To run PowerShell there, send an encoded command, so that no quote or pipe is lost:

```powershell
$command = "`$ProgressPreference = 'SilentlyContinue'; Get-ChildItem D:\DiamondDogs\build\profiler_captures"
$encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($command))
ssh -o BatchMode=yes fuchs@192.168.0.188 "powershell -NoProfile -EncodedCommand $encoded"
```

  Without `$ProgressPreference = 'SilentlyContinue'`, the output starts with `#< CLIXML` progress records.

## Long runs on BARKBOX

A command that SSH runs stops when the connection closes. For a run of hours (PlanetGen at higher order), start a
detached process that writes a log, and check the log later:

```powershell
Start-Process -FilePath <exe> -ArgumentList '<args>' -WorkingDirectory <folder> -RedirectStandardOutput run.log -RedirectStandardError run.err -WindowStyle Hidden
```

Check that this process outlives the SSH session before you trust it with a long run (not tested yet). A one-shot
scheduled task is the fallback; ask the author first, because it is a standing setting.

## When it fails

- **Timeout:** first check that the laptop is still 192.168.0.167 (DHCP can change it; then update the firewall rule
  with `Set-NetFirewallRule -Name '{30B4F02A-...}' -RemoteAddress <new ip>`, or reserve the address on the router).
  Check that BARKBOX's Ethernet is still Private. The first attempt timed out and a later one worked with no change on
  the Windows side, so the TP-Link router or the Wi-Fi link may also drop traffic. `pktmon filter add -p 22; pktmon
  start --capture --comp nics` on BARKBOX shows whether the SYNs arrive.
- **Host key verification failed:** the laptop does not know BARKBOX's key yet, or the key changed. Compare with
  `ssh-keygen -lf C:\ProgramData\ssh\ssh_host_ed25519_key.pub` on BARKBOX before you accept it.
- **Password prompt:** the line in `administrators_authorized_keys` is wrong. It must be the whole line
  (`ssh-ed25519 AAAA... COYOTELEGION`), not the base64 part alone.
- Ping does not work in either direction: inbound ICMP is off on both hosts. That is expected.
