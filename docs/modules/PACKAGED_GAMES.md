# Packaged games

`xenon-package` turns a prepared game module into one download that someone
else can play: a zip, or a single program that unpacks itself. The package
holds Xenon's runtime, the module and a small player program. It never holds
game files. The player adds their own disc image and add-ons.

## Before you share one

The module library inside a package is compiled from the game's own code. The
packager cannot decide whether you may give that to other people; that is for
you to settle before you publish a package. It does refuse disc images, Xbox
360 executables, title updates and console packages, and recognises them by
what they contain, not by their names.

## Making a package

Prepare the module first ([Game preparation](../development/GAME_PREPARATION.md)),
then:

```text
xenon-package --module <module folder>
              --native-extension <the library xenon-prepare built>
              --name "Project Gracemeria 120 fps" --package-version 1.0.0
              --output Gracemeria-120.zip
```

| Option | Meaning |
| --- | --- |
| `--format zip\|exe` | A zip (default), or a single program (Windows) |
| `--game <name>` | The game's name as shown to players. Default: from the module |
| `--repo owner/name` | The GitHub repository it is released in, so launchers can look for updates there |
| `--settings <json>` | What the game starts with; see below |
| `--notes <text file>` | What you changed; becomes part of the package's `README.txt` |
| `--runtime-dir`, `--player`, `--licenses` | Where those parts are, when not beside `xenon-package` |
| `--overwrite`, `--json` | Replace the output file; print the result as JSON |

`xenon-package --verify <package>` checks a finished package: that it holds
exactly the files it lists, that none is damaged and that none is game content.

Exit codes: `0` done, `1` usage, `2` an input is missing or unusable, `3` an
input is game content, `4` the package could not be written. Nothing is left
behind after an error.

### Settings

```json
{
  "launch": { "renderer": "D3D12" },
  "env": { "GRACEMERIA_FRAME_FORCE_INTERVAL": "1" }
}
```

`launch` takes fields of the [runtime host's launch configuration](../runtime/RUNTIME_HOST.md)
and `env` takes environment variables, as text. Paths and other fields that
the player's PC decides are refused, and so are system variables such as
`PATH`. A variable the player has set themselves wins over the package's.

## What the player does

1. Unpack the zip, or put the single program in a folder.
2. Put the disc image (`.iso`, or an extracted disc folder), any add-ons and,
   if the module needs it, the title update beside the program.
3. Start the program.

It then moves those files into order and starts the game:

```text
Test Flight/
  Test Flight.exe
  Game/              the disc image
  DLC/<add-on>/      one folder per add-on, under its own name
  Updates/<name>/    the title update
  Saves/  Screenshots/  Data/
  runtime/  module/  licenses/
```

- Files are recognised by their content. Another game's files, second copies
  and everything it does not know stay where they are.
- Nothing is ever replaced. Two add-ons with the same name become `Name` and
  `Name (2)`.
- The disc, with the title update if there is one, must give exactly an
  executable the module was compiled from. Otherwise the program says what is
  missing or which file is another release.
- A newer version of a package replaces the package's own files and leaves the
  game, add-ons, saves and screenshots alone.
- If its folder cannot be written to, saves go to the user's local application
  data folder.

`--organise` sorts the files without starting the game; `--prepare` also
checks that they fit.

## RecompLauncher

Every package carries a `recomplauncher.json`, the open description that
[RecompLauncher](https://github.com/elripalda/RecompLauncher) reads. It names
the disc image, title update and up to 24 add-ons as inputs, checks their title
ID and passes them on the command line (`--data=`, `--game=`, `--update=`,
`--dlc1=` and so on). Files given this way are used where they are, not moved.
Release the package on GitHub and pass `--repo` so that it can be updated.

## Implementation

| Part | Where |
| --- | --- |
| Packager | `tools/xenon_package/` |
| Player program | `tools/xenon_player/` |
| Tests | `tests/package/` |

Windows packages carry the DLLs the runtime imports, including the Visual C++
runtime from the redistributable folder of the Visual Studio on the packaging
PC. The player program itself needs none. Packages for Linux are zips only.
