# Parcel

![Parcel](docs/screenshot.png)

Track parcels from AliExpress, Amazon, iHerb and any carrier. Nothing runs in the background, only while the window is open:

- **Update (U)** runs when the app opens, every hour while it stays open, and whenever you press U. No Claude needed:
  1. With Gmail connected (G), it reads the shops' order emails. Every folder counts, the trash too, since a filter may move these emails straight there. An email is read once; orders last heard of more than 30 days ago, delivered or cancelled ones, and parcels you removed or archived are left alone.
     - **AliExpress:** "order confirmed" adds the order as waiting to ship, "order shipped" marks it shipped (that email has no tracking number yet), and "Package …" emails give its tracking number (the order is in the email's links). When AliExpress packs several orders together, they become one parcel, "… + 4 more", with every item's name and picture in its details.
     - **iHerb:** "Order Confirmed" adds the order as waiting to ship, and "Order Shipped" and "Update on Your Order" emails give its tracking number, carrier (such as Exelot) and expected date, from the link to iHerb's tracking page.
     - **Amazon:** "Ordered" and "Shipped" emails add the order with its expected date and a link to Amazon's tracking page (O opens it). They never contain the carrier's tracking number, so the order stays listed under its order number. When the carrier sends you a number, select the order and press T ("Add tracking number"): the number takes the order's place, keeping its name and date, and tracking takes over from there.
     - The item's picture comes from the email too: the shop's own product photo, shown in the list and beside the name. It is downloaded once, only from the shop's image server, into `images/` beside the data, and goes when you remove the parcel.
  2. Then it fetches tracking: iHerb parcels from iHerb's public tracking page, which follows iHerb's carriers, and every other parcel from Cainiao, AliExpress's logistics network. Both use the JSON behind the public tracking page, which isn't an official API: if either changes it, the window says so. When Cainiao asks for a CAPTCHA instead of answering, the window says that, and Parcel leaves Cainiao alone for 6 hours (closing the window or pressing U doesn't shorten it). When Cainiao says a package travels under a newer number (AliExpress sometimes gives one for the last stretch), the entry takes that number and keeps the old one as its earlier number, with the events from before it: two entries for the same package become one.
- **Refresh with Claude (R)** is the fallback, for when the above isn't enough. It runs Claude Code with Claude in Chrome in your own signed-in browser: it finds new orders on your AliExpress order page, and looks up hand-added numbers Cainiao doesn't know on Israel Post's tracking site first, then parcelsapp.com or 17track.net. It records what it finds through `parcel add` and `parcel update`, and the app then fetches the new parcels' tracking from Cainiao.

## Gmail

Parcel reads Gmail through Google's API with read-only access (`gmail.readonly`), and only searches for the shops' order emails (from `transaction@notice.aliexpress.com`, Amazon's `auto-confirm`, `shipment-tracking`, `order-update` and `payments-messages` addresses, and iHerb's `noreply` addresses). It needs your own OAuth client, since Parcel has no Google project of its own:

1. In the [Google Cloud console](https://console.cloud.google.com/), in a project with the Gmail API enabled, create an OAuth client of type **Desktop app**, and add yourself as a test user on the consent screen (or publish the app: a "Testing" app's sign-in lasts only 7 days).
2. Download its JSON and save it as `~/.config/parcel/google-client.json`.
3. Press G in Parcel (or run `parcel mail connect`) and allow access in the browser. Google may warn that the app isn't verified: it is your own.

The token is kept in the desktop keyring (through `secret-tool`), never in a file. `parcel mail disconnect` forgets it and revokes it at Google.

A refresh can only read. Claude may use the browser and this app's own command, and every other tool is refused (`--permission-mode dontAsk`). Its instructions are in `src/refresh-prompt.md`. A refresh runs on Sonnet, whatever your Claude Code default is, and uses your Claude plan's usage; Update doesn't.

## Shortcuts

| Key | Action |
| --- | --- |
| A | Add a tracking number |
| T | Add the tracking number of the selected order |
| U | Update: shop emails, then tracking from Cainiao and iHerb |
| G | Connect Gmail |
| R | Find new orders with Claude in Chrome, if all else fails |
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
parcel add <number> [--name TEXT] [--source manual|aliexpress|amazon|iherb] [--order ID]
parcel update <number> [--status pending|transit|pickup|delivered|problem] [--summary TEXT]
                       [--carrier TEXT] [--eta TEXT] [--name TEXT] [--events JSON-ARRAY]
parcel track                     read new shop emails, then fetch tracking from Cainiao and iHerb
parcel mail connect|disconnect|status
parcel mail show <id>            what Parcel reads from one email
parcel archive|unarchive <number>
parcel remove <number>
```

Archived parcels stay in the app, under the Archive tab, and a refresh leaves them alone. A removed parcel is remembered (`parcel removed`), so a refresh never adds it back from the shop; adding its number by hand tracks it again.

Data lives in `~/.local/share/parcel/parcels.json` (or `$PARCEL_DATA`), and the ids of the emails already read in `mail.json` beside it. Each refresh writes what Claude did (pages, commands, errors, cost) to `refresh.log` beside it; the one before is kept as `refresh.log.1`.

## Install

Parcel is a Linux desktop app built with Qt 6, made for [Omarchy](https://omarchy.org) (it follows Omarchy's theme and language), and it runs on other Arch-based systems too. On Omarchy everything it needs is already there; elsewhere on Arch:

```
sudo pacman -S --needed base-devel cmake git qt6-base qt6-declarative qt6-svg qt6-wayland libsecret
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
