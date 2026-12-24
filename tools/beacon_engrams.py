#!/usr/bin/env python3
"""Turns a Beacon project's Engram Control settings into CraftControl rule lists.

Reads a .beacon project file (plain JSON, or Beacon's compressed format: an 8-byte marker followed by a
gzip'd tar holding Manifest.json and vN.json) and prints a config.json "Maps" section with one Block or
BlockCraft list per config set.

Which engrams count as removed:
  - An engram Beacon marks Hidden is removed.
  - With "Only Allow Specified Engrams" (whitelist mode) on, every engram without a Hidden setting is
    removed too. Those can't be listed from the project alone: Beacon stores only the engrams you changed,
    not the full catalog. The script says how many sets are in whitelist mode and lists the engrams that
    are explicitly allowed, so you can see what the whitelist keeps.

Usage:
  python beacon_engrams.py Dragontopia.beacon --map Dragontopia_WP
  python beacon_engrams.py Dragontopia.beacon --map Dragontopia_WP --list BlockCraft --set "Base"
  python beacon_engrams.py Dragontopia.beacon --summary
  python beacon_engrams.py Dragontopia.beacon --map Dragontopia_WP --skip-file dragontopia-skip.txt

--skip-file names a text file of item classes to leave out (one per line, # starts a comment): engrams you
hid in Beacon only to tidy the engram list (duplicates, mod pieces that one engram covers), which should
stay usable. Those stay hidden through Beacon's whitelist; CraftControl doesn't need them.

Only Python's standard library is needed. Server passwords and other encrypted project data are never
read or decrypted.
"""

import argparse
import gzip
import io
import json
import struct
import sys
import tarfile

# Beacon.Project.BinaryFormatLEBOM / BinaryFormatBEBOM: the first 8 bytes of a compressed project.
BINARY_MARKERS = {2916000471902660912, 3470482855257601832}
ENGRAM_GROUPS = ("ArkSA.EngramControl", "Ark.EngramControl")
BASE_SET_ID = "94c9797d-857d-574a-bdb9-30ee6543ed12"


def load_project(path):
    """The project's data dictionary (the part with configSets and configSetData)."""
    with open(path, "rb") as handle:
        raw = handle.read()

    if len(raw) >= 8:
        little, big = struct.unpack("<Q", raw[:8])[0], struct.unpack(">Q", raw[:8])[0]
        if little in BINARY_MARKERS or big in BINARY_MARKERS:
            return load_archive(raw[8:])

    if raw[:2] == b"\x1f\x8b":
        raw = gzip.decompress(raw)
    text = raw.decode("utf-8-sig")
    return json.loads(text)


def load_archive(data):
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:*") as archive:
        best_name, best_version = None, -1
        for member in archive.getmembers():
            name = member.name.rsplit("/", 1)[-1]
            if member.isfile() and name.startswith("v") and name.endswith(".json") and name[1:-5].isdigit():
                version = int(name[1:-5])
                if version > best_version:
                    best_name, best_version = member.name, version
        if best_name is None:
            raise ValueError("compressed project without a vN.json inside")
        return json.loads(archive.extractfile(best_name).read().decode("utf-8-sig"))


def config_sets(project):
    """[(set id, set name, set data dict)] in the project's order."""
    sets = []
    data = project.get("configSetData")
    definitions = project.get("configSets")
    if isinstance(data, dict):
        names = {}
        if isinstance(definitions, list):
            for definition in definitions:
                if isinstance(definition, dict):
                    names[definition.get("configSetId")] = definition.get("name")
        for set_id, set_data in data.items():
            if isinstance(set_data, dict):
                name = names.get(set_id) or ("Base" if set_id == BASE_SET_ID else set_id)
                sets.append((set_id, name, set_data))
        return sets

    # Older projects: "Config Sets" by name, or a single "Configs".
    if isinstance(project.get("Config Sets"), dict):
        for name, set_data in project["Config Sets"].items():
            if isinstance(set_data, dict):
                sets.append((name, name, set_data))
    elif isinstance(project.get("Configs"), dict):
        sets.append((BASE_SET_ID, "Base", project["Configs"]))
    return sets


def engram_group(set_data):
    for key in ENGRAM_GROUPS:
        group = set_data.get(key)
        if isinstance(group, dict):
            # Groups with encrypted parts are saved as {"Plain": {...}, "Encrypted": {...}}.
            if isinstance(group.get("Plain"), dict):
                group = group["Plain"]
            return key, group
    return None, None


def class_name(blueprint):
    """The item class from a Beacon blueprint reference: classString, else the last part of the path."""
    if not isinstance(blueprint, dict):
        return None, None
    label = blueprint.get("label") or ""
    cls = blueprint.get("classString") or ""
    if not cls:
        path = blueprint.get("path") or ""
        if "." in path:
            cls = path.rsplit(".", 1)[-1]
        elif "/" in path:
            cls = path.rsplit("/", 1)[-1]
        if cls and not cls.endswith("_C"):
            cls += "_C"
    return (cls or None), label


def engram_entries(group):
    """[(class, label, hidden or None)] for every engram the group has settings for."""
    entries = []
    overrides = group.get("Overrides")
    if isinstance(overrides, dict) and isinstance(overrides.get("Attributes"), list):
        for attributes in overrides["Attributes"]:
            if not isinstance(attributes, dict):
                continue
            cls, label = class_name(attributes.get("Blueprint"))
            if cls:
                hidden = attributes.get("Hidden")
                entries.append((cls, label, hidden if isinstance(hidden, bool) else None))
    elif isinstance(group.get("Engrams"), dict):
        # Older format: path -> behaviours.
        for path, behaviours in group["Engrams"].items():
            cls, _ = class_name({"path": path})
            hidden = behaviours.get("Hidden") if isinstance(behaviours, dict) else None
            if cls:
                entries.append((cls, "", hidden if isinstance(hidden, bool) else None))
    return entries


def main():
    parser = argparse.ArgumentParser(description="Beacon Engram Control -> CraftControl rule lists")
    parser.add_argument("project", help="the .beacon project file")
    parser.add_argument("--map", default="MapName_WP", help="map name for the Maps section (default MapName_WP)")
    parser.add_argument("--list", default="Block", choices=["Block", "BlockCraft"], help="which CraftControl list to fill")
    parser.add_argument("--set", dest="set_name", help="only this config set (by name)")
    parser.add_argument("--summary", action="store_true", help="only describe what the project holds")
    parser.add_argument("--skip-file", help="text file of item classes to leave out, one per line")
    args = parser.parse_args()

    skip = set()
    if args.skip_file:
        with open(args.skip_file, encoding="utf-8-sig") as handle:
            for line in handle:
                entry = line.split("#", 1)[0].strip()
                if entry:
                    skip.add(entry.lower() if entry.lower().endswith("_c") else entry.lower() + "_c")

    project = load_project(args.project)
    sets = config_sets(project)
    if args.set_name:
        sets = [s for s in sets if (s[1] or "").lower() == args.set_name.lower()]
        if not sets:
            sys.exit("no config set named " + args.set_name)

    blocked = []
    for set_id, set_name, set_data in sets:
        key, group = engram_group(set_data)
        if group is None:
            print(f"Set '{set_name}': no Engram Control", file=sys.stderr)
            continue
        whitelist = bool(group.get("Whitelist Mode"))
        entries = engram_entries(group)
        hidden = [e for e in entries if e[2] is True]
        allowed = [e for e in entries if e[2] is False]
        print(f"Set '{set_name}' ({key}): whitelist mode {'ON' if whitelist else 'off'}, {len(entries)} engram(s) with settings, "
              f"{len(hidden)} hidden, {len(allowed)} explicitly allowed", file=sys.stderr)
        if whitelist:
            print("  Whitelist mode: every engram not listed as allowed is also removed, but the project only stores the "
                  "engrams you changed, so those can't be listed here.", file=sys.stderr)
        if args.summary:
            for cls, label, state in entries:
                mark = "hidden " if state is True else "allowed" if state is False else "-      "
                print(f"  {mark} {cls}  {label}", file=sys.stderr)
            continue
        for cls, label, _ in hidden:
            if cls.lower().startswith("engramentry"):
                print(f"  note: {cls} is an engram entry, not an item class; look up its item", file=sys.stderr)
            if cls.lower() in skip:
                continue
            if cls not in blocked:
                blocked.append(cls)

    if args.summary:
        return

    if skip:
        print(f"Skipped {len(skip)} class(es) from {args.skip_file}", file=sys.stderr)
    section = {"Maps": {args.map: {args.list: sorted(blocked, key=str.lower)}}}
    print(json.dumps(section, indent=2))


if __name__ == "__main__":
    main()
