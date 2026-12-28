# miniaudio 0.11.26

By David Reid. Public domain (Unlicense) or MIT-0: see `LICENSE`. Copied from https://github.com/mackron/miniaudio at
the tag `0.11.26`, commit `877ea4a7c2601c7b0f2a44e83dfac42e6470fea6`.

Only `miniaudio.h`, `miniaudio.c` and `LICENSE` are here, and they are not modified. The root `CMakeLists.txt` has the
target and its definitions.

Do not add a file named `VERSION` to this folder. It is on the include path, and on Windows `#include <version>` then
finds it instead of the standard header.
