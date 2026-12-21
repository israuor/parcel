# Parcel

![Parcel](docs/screenshot.png)

Track parcels from AliExpress and any carrier. Nothing runs in the background: you press **Refresh**, and Claude Code, using Claude in Chrome in your own signed-in browser, reads your recent AliExpress orders and looks up the numbers you added by hand on parcelsapp.com (falling back to 17track.net). It records each parcel through `parcel update`, and the window shows it as soon as it's written.

A refresh can only read. Claude may use the browser and this app's own command, and every other tool is refused (`--permission-mode dontAsk`). Its instructions are in `src/refresh-prompt.md`. Each refresh uses your Claude plan's usage.

## Shortcuts

| Key | Action |
| --- | --- |
| A | Add a tracking number |
| R | Refresh with Claude in Chrome |
| Esc | Stop the refresh |
| ↑ ↓ | Pick a parcel |
| O | Open the tracking page |
| C | Copy the tracking number |
| E | Move to the archive, or restore from it |
| Tab | Switch between parcels and the archive |
| Del | Remove the parcel |
| ? | Show the shortcuts |
| Q | Quit |

## Command line

```
parcel list [--json]
parcel add <number> [--name TEXT] [--source manual|aliexpress] [--order ID]
parcel update <number> [--status pending|transit|pickup|delivered|problem] [--summary TEXT]
                       [--carrier TEXT] [--eta TEXT] [--name TEXT] [--events JSON-ARRAY]
parcel archive|unarchive <number>
parcel remove <number>
```

Archived parcels stay in the app, under the Archive tab, and a refresh leaves them alone. A removed parcel is remembered (`parcel removed`), so a refresh never adds it back from the shop; adding its number by hand tracks it again.

Data lives in `~/.local/share/parcel/parcels.json` (or `$PARCEL_DATA`).

## Install

Parcel is a Linux desktop app built with Qt 6, made for [Omarchy](https://omarchy.org) (it follows Omarchy's theme and language), and it runs on other Arch-based systems too. On Omarchy everything it needs is already there; elsewhere on Arch:

```
sudo pacman -S --needed base-devel cmake git qt6-base qt6-declarative qt6-svg qt6-wayland
```

Then:

```
git clone https://github.com/israuor/parcel.git
cd parcel
bin/build
cmake --install build --prefix ~/.local
```

Parcel is then in the app launcher. To update later: `git pull`, `bin/build`, and the install line again.

**For Refresh** you need [Claude Code](https://claude.com/claude-code), signed in to your own Claude account, and the [Claude in Chrome](https://claude.com/chrome) extension in Chrome or Brave. Without them, adding numbers, the archive and "Open tracking page" still work.

## Develop

`bin/build`, then `bin/test` runs the tests offscreen.
