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

## Copy-on-write

- Writes stay in the process. `Flush` returns `PrivateWrites`, because nothing reaches the file.
- **Windows reserves memory (commit) for each mapped byte when the view opens**, not when a page changes. A whole planet of 12 GB reserves 12 GB.
  Map the whole file with `ReadOnly`, and with `CopyOnWrite` only the range that you change (`OpenOptions::Offset`, `Size`).
- An offset can be any byte. Windows maps from steps of 64 KB, so the view starts a little earlier inside; the spans start at the byte that you asked for.

## Flush

- `Flush` hands the changed pages to the system. Another process sees them before that already.
- `FlushDurable` also waits until the bytes and the metadata are on the disk. With a range it writes only the pages of that range, but the metadata of the whole file.
