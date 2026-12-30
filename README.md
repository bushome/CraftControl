```
 _____            __ _   _____             _             _          _____
/  __ \          / _| | /  __ \           | |           | |        |_____|___
| /  \/_ __ __ _| |_| |_| /  \/ ___  _ __ | |_ _ __ ___ | |          | |
| |   | '__/ _` |  _| __| |    / _ \| '_ \| __| '__/ _ \| |     _____|_|_____
| \__/\ | | (_| | | | |_| \__/\ (_) | | | | |_| | | (_) | |    \___________/
 \____/_|  \__,_|_|  \__|\____/\___/|_| |_|\__|_|  \___/|_|       |_____|
                                                                 /_______\
```
Server plugin for ARK: Survival Ascended and ARK: Survival Evolved that sets, per map, which items can't be
crafted and which items can't be used, without touching the engram list or player profiles.

Players keep everything they have and can still learn every engram. On a map with a rule, the items just
don't work there:

- **Block:** the item can't be crafted, used, equipped or placed. Items already equipped or held go back into
  the inventory within a second; nothing is deleted.
- **BlockCraft:** the item can't be crafted but still works (rewards you don't want copied).
- **BlockPlace:** a structure class that can't be placed, named the way `DestroyAll` takes it.

Rules come from a `Global` section plus one section per map, so one `config.json` can go to every server.
`CraftControl.Status` shows what is in force; `CraftControl.Reload` re-reads the config.

**Status:** version 1.4, first release. [`ASA/README.md`](ASA/README.md) has a short list of what to check after
installing.

**Last maintenance release before the server API's fmt/spdlog update.** Version 1.4 works on every API version and
fork that uses the old spdlog 0.16 / fmt 4.1, and stays available under Releases. The updated API is planned to keep
loading plugins built for the old one. Once the next version of this plugin is out, 1.4 is marked as deprecated and
gets no more patches.

| Folder | Game | Server API (submodule) | Player key |
|---|---|---|---|
| [`ASA`](ASA/README.md) | ARK: Survival Ascended | [AsaApi](https://github.com/bushome/AsaApi) at `ASA/extern/AsaApi` | EOS ID |
| [`ASE`](ASE/README.md) | ARK: Survival Evolved | [AseApi](https://github.com/bushome/AseApi-Aquatica) at `ASE/extern/AseApi` | SteamID64 |

Clone with submodules:

```
git clone --recurse-submodules https://github.com/bushome/CraftControl.git
```

or, in an existing clone:

```
git submodule update --init --recursive
```

## Development

Developed with AI assistance (Claude Opus 5.5). Every change is reviewed and tested on a dedicated test server
before going live.
Work from 2026-12-21 onward uses Claude Opus 5.6 in place of Opus 5.5.
