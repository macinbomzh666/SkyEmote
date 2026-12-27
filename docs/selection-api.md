# Solo emote selection API

Include [SkyEmoteSelectionAPI.h](../src/core/SkyEmoteSelectionAPI.h) in your
Windows x64 SKSE plugin. Resolve the export after plugins have loaded. If
SkyEmote is absent or the requested version is unavailable, disable the
integration.

```cpp
#include "SkyEmoteSelectionAPI.h"
#include <Windows.h>

const SkyEmoteSelectionAPI::InterfaceV2* FindSelectionAPI()
{
    namespace api = SkyEmoteSelectionAPI;
    const auto dll = GetModuleHandleW(L"SkyEmote.dll");
    if (!dll) return nullptr;
    const auto get = reinterpret_cast<api::GetInterface>(
        GetProcAddress(dll, api::exportName));
    const auto* table = get ? get(api::version) : nullptr;
    return table && table->size >= sizeof(api::InterfaceV2) ? table : nullptr;
}
```

SkyEmote owns the returned table. Use these calls to build your picker.

1. Wait for `ready()` before reading the catalogue. An empty catalogue can be ready.
2. Call `list(nullptr, 0)` for the number of visible solo emotes. Allocate that
   many `Entry` objects and call `list(entries.data(), count)`. The return value
   is the total count even when the buffer is smaller.
3. Display `label.name` and `label.pack`. Save the two IDs in `key` with your
   mod's settings. All fields are null-terminated UTF-8. Labels may be truncated.
4. Call `describe(&key, &label)` to resolve a saved choice. Aliases and hidden
   emotes can still resolve. Handle a missing pack or emote by offering a new choice.
5. Call `queuePlay(&key)` on the game thread when you want the player to perform
   the emote. A true result means the request entered the queue. Actor state or
   a newer request can still prevent playback.

Reading the catalogue never starts an emote. The API includes solo one-shots,
loops and variants. Paired actions and Stop commands are excluded.
