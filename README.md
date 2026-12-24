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

**Status:** 0.1, first test build. Not yet run on a server; see [`ASA/README.md`](ASA/README.md) for what the
first test has to show.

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
