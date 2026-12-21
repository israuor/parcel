# Parcel

Track parcels from AliExpress, Amazon and any carrier. Nothing runs in the background: you press **Refresh**, and Claude Code, using Claude in Chrome in your own signed-in browser, reads your recent AliExpress orders and looks up the numbers you added by hand on parcelsapp.com (falling back to 17track.net). It records each parcel through `parcel update`, and the window shows it as soon as it's written.

A refresh can only read. Claude may use the browser and this app's own command, and every other tool is refused (`--permission-mode dontAsk`). Its instructions are in `src/refresh-prompt.md`. Each refresh uses your Claude plan's usage.

Claude in Chrome blocks Amazon sites, so add Amazon parcels by hand (A), with the carrier's tracking number from Amazon's "Track package" page and "From Amazon" picked.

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
parcel add <number> [--name TEXT] [--source manual|aliexpress|amazon] [--order ID]
parcel update <number> [--status pending|transit|pickup|delivered|problem] [--summary TEXT]
                       [--carrier TEXT] [--eta TEXT] [--name TEXT] [--events JSON-ARRAY]
parcel archive|unarchive <number>
parcel remove <number>
```

Archived parcels stay in the app, under the Archive tab, and a refresh leaves them alone. A removed parcel is remembered (`parcel removed`), so a refresh never adds it back from the shop; adding its number by hand tracks it again.

Data lives in `~/.local/share/parcel/parcels.json` (or `$PARCEL_DATA`).

## Build

`bin/build`, `bin/test`, then `cmake --install build --prefix ~/.local` to put it in the app launcher.
