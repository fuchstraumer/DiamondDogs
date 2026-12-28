# io: mapped files

`MappedFile` maps a file, or a range of it, into memory. Only `src/io/MappedFileWin32.cpp` touches Win32.

## Who may open the file at the same time

| Opened as | `Exclusive` | `SingleWriter` | `Unrestricted` |
|---|---|---|---|
| `ReadWrite` | nobody else | readers | everybody, deletion too |
| `ReadOnly`, `CopyOnWrite` | readers, no writer | readers and one writer | everybody, deletion too |

- Both sides must agree. A reader with `Exclusive` cannot open a file that a writer has open.
- With `SingleWriter` a reader sees the changes of the writer at once. A `CopyOnWrite` view sees them too, in each page that it has not changed itself.
  Use `Exclusive` for a file that must stay as it is while it is open, such as a checkpoint.
- `Create` fails when another handle has the file mapped. It does not cut a file that somebody reads.

## Compressed files

- `Create` with `StorageIntent::Compressed` asks the file system to compress the file while it is written. Every program reads it as a normal file, through a mapping too.
- A volume that cannot compress stores the file plain, and `Create` still succeeds. `Storage` tells which one you got.
- On Windows this is NTFS compression. `CreateFileW` ignores `FILE_ATTRIBUTE_COMPRESSED`, so `Create` sends `FSCTL_SET_COMPRESSION` to the new file.
- Planet data gets 2.6 to 2.7 times smaller. The compression costs CPU time when the pages go to the disk, so `FlushDurable` waits longer.
- `CompressFile` (`FileStorage.hpp`) compresses a finished file in place. Use it when a full disk must fail cleanly: `Create` with `Plain` takes the full size first, and a file that is
  compressed while it is written takes its space only when the pages go to the disk. It was not slower in a test with 192 MB files (2.0 to 3.6 s, against 2.1 to 4.2 s).
- `SizeOnDisk` returns the bytes that a file takes on its volume.
- `compact /c /exe:XPRESS16K <file>` packs a finished file harder. `Storage` calls such a file `Plain`, and a write to it unpacks it.

## Copy-on-write

- Writes stay in the process. `Flush` returns `PrivateWrites`, because nothing reaches the file.
- **Windows reserves memory (commit) for each mapped byte when the view opens**, not when a page changes. A whole planet of 12 GB reserves 12 GB.
  Map the whole file with `ReadOnly`, and with `CopyOnWrite` only the range that you change (`OpenOptions::Offset`, `Size`).
- An offset can be any byte. Windows maps from steps of 64 KB, so the view starts a little earlier inside; the spans start at the byte that you asked for.

## Flush

- `Flush` hands the changed pages to the system. Another process sees them before that already.
- `FlushDurable` also waits until the bytes and the metadata are on the disk. With a range it writes only the pages of that range, but the metadata of the whole file.
