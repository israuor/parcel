# Parcel

![Parcel](docs/screenshot.png)

Track parcels from AliExpress and any carrier. Nothing runs in the background, only while the window is open:

- **Update (U)** fetches tracking from Cainiao, AliExpress's logistics network, when the app opens, every hour while it stays open, and whenever you press U. No account, key or Claude needed. It uses the JSON behind Cainiao's public tracking page, which isn't an official API: if Cainiao changes it, the window says so.
- **Refresh with Claude (R)** runs Claude Code with Claude in Chrome in your own signed-in browser: it finds new orders on your AliExpress order page, and looks up hand-added numbers Cainiao doesn't know on Israel Post's tracking site first, then parcelsapp.com or 17track.net. It records what it finds through `parcel add` and `parcel update`, and the app then fetches the new parcels' tracking from Cainiao.

A refresh can only read. Claude may use the browser and this app's own command, and every other tool is refused (`--permission-mode dontAsk`). Its instructions are in `src/refresh-prompt.md`. A refresh runs on Sonnet, whatever your Claude Code default is, and uses your Claude plan's usage; Update doesn't.

## Shortcuts

| Key | Action |
| --- | --- |
| A | Add a tracking number |
| U | Update tracking from Cainiao |
| R | Find new orders with Claude in Chrome |
| Esc | Stop the refresh |
| ↑ ↓ | Pick a parcel |
| O | Open the tracking page |
| C | Copy the tracking number |
| E | Move to the archive, or restore from it |
| Tab | Switch between parcels and the archive |
| Del | Remove the parcel |
| L | Open the last refresh's log |
| ? | Show the shortcuts |
| Q | Quit |

## Command line

```
parcel list [--json]
parcel add <number> [--name TEXT] [--source manual|aliexpress] [--order ID]
parcel update <number> [--status pending|transit|pickup|delivered|problem] [--summary TEXT]
                       [--carrier TEXT] [--eta TEXT] [--name TEXT] [--events JSON-ARRAY]
parcel track
parcel archive|unarchive <number>
parcel remove <number>
```

Archived parcels stay in the app, under the Archive tab, and a refresh leaves them alone. A removed parcel is remembered (`parcel removed`), so a refresh never adds it back from the shop; adding its number by hand tracks it again.

Data lives in `~/.local/share/parcel/parcels.json` (or `$PARCEL_DATA`). Each refresh writes what Claude did (pages, commands, errors, cost) to `refresh.log` beside it; the one before is kept as `refresh.log.1`.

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
