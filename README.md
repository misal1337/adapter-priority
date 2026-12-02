# Adapter Priority v1.1

Choose which network adapter Windows uses for the internet.

<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/screenshot-light.png">
  <img src="docs/screenshot-dark.png" width="680" alt="Adapter Priority: two adapters, each with its internet provider's name and logo, its metrics and Make primary; public and local IP addresses blurred">
</picture>

*IP addresses blurred for the screenshot (the eye button at the top right does the same for the public ones).*

- **Windows sends new internet connections through…** shows the adapter Windows really uses for IPv4 and for IPv6. It asks Windows directly: a socket is pointed at a public address (nothing is sent) and Windows' choice of source address names the adapter.
- Each adapter card shows each protocol's metric and **Cost**: the default route's metric plus the interface metric, which is the number Windows compares. The lowest cost of each family wins.
- **Make primary** (header) makes the adapter primary for both IPv4 and IPv6; **Primary** on a protocol line does just that protocol. That adapter gets metric 5, and the others get 25, 35, … in their current order. Where a router hands out a lower route metric (an IPv6 router at "high" preference gives 16, one at the usual "medium" gives 256), the others get raised further so that the chosen adapter's cost really is the lowest.
- **− / +** change a metric by 1 (Shift-click: 10). **Auto** gives the metric back to Windows, which picks one from the link speed.
- **IPv4 / IPv6** turn the protocol on or off for that adapter, the same as ticking it in the adapter's Properties. The **On** switch enables or disables the whole adapter.
- **Prefer IPv4 over IPv6** is Windows' own setting for this (`DisabledComponents` bit 0x20 under `Tcpip6\Parameters`). It takes effect after a restart.
- **Automatic for all** gives every metric back to Windows. **Restore original** brings back the settings recorded the first time the app ran.
- Each card names its adapter and the speed it's connected at, e.g. `eth0 · Marvell AQtion AQC113 · 10 Gbps`. Ethernet adapters are **eth0, eth1, eth2…** in the order Windows created them (the order of its own "Ethernet", "Ethernet 2" defaults), so renaming a connection doesn't change them. Long device names are shortened and the chipset is named from the PCI ID database; when both say the same maker, only the chipset is shown. Chipsets carry their speed or Wi‑Fi generation, e.g. `Intel I226-V (2.5G)`, `Realtek RTL8852CE (Wi-Fi 6E)`. Realtek USB Ethernet (RTL8153/8156/8157/8159) and common USB Wi‑Fi sticks are named by their USB IDs, and Intel Wi‑Fi built into the processor (CNVi) by the module the driver names, e.g. `Intel BE211 (CNVio3, Wi-Fi 7)`. A Wi‑Fi card's speed is read every 5 seconds, as it changes with the signal. Nothing is read while the window is minimized.
- Each card shows the internet provider behind the adapter, its public IPv4 and IPv6 addresses and its logo, looked up through that adapter itself, so an adapter that a router sends out another line shows that line. The provider and addresses come from [ip.sb](https://ip.sb/) (with [ipinfo.io](https://ipinfo.io/) and [ipify](https://www.ipify.org/) as fallbacks). The logo comes from a per-network (ASN) logo set; for a provider that isn't in it, it's the provider's website icon: the website comes from [PeeringDB](https://www.peeringdb.com/) or, for networks not listed there, the email domain in the internet registries' public RDAP records, and the icon from Google's site-icon service. A logo that would vanish into the card's background is shown on a small contrasting tile.
- **IP settings** on each card opens the adapter's own settings, as Windows Settings' "Edit IP settings" and "DNS server assignment": IPv4 from the router (DHCP) or typed in (address, subnet mask as `255.255.255.0` or `24`, gateway), IPv6 automatic or typed in (address, prefix length, gateway), and DNS from the network, from Cloudflare, Google, Quad9, OpenDNS or AdGuard, or typed in. DNS can be encrypted (DNS over HTTPS, Windows 11): **Encrypted only**, or **Fallback allowed** to plain DNS when HTTPS fails; typed-in servers no provider runs can be given their own DoH address. Save shows the UAC prompt and makes the change at once.
- The top-right buttons check for updates, blur the public IPs (for screenshots) and switch between dark and light. Hovering one says what it does.
- **Updates:** the app asks GitHub for the newest release 10 seconds after it starts and once a day, and the arrows button asks at once. If there is one, the button turns into a download arrow with a dot; press it and the app downloads the new exe, checks it against the SHA-256 fingerprint GitHub publishes for it, puts it in place of the old one and restarts. If the app's folder can't be written to, the release page opens in your browser instead.

Nothing changes until **Apply**. Apply shows the UAC prompt, which is the only confirmation; the elevated copy makes all the changes at once.

## Why metrics seem not to work

- Metrics rank adapters **within** IPv4 and **within** IPv6. Apps try IPv6 first, so if only one adapter has IPv6, most traffic goes through it whatever the IPv4 metrics say. Turn IPv6 off on that adapter, or tick **Prefer IPv4 over IPv6**.
- With **Auto** on, Windows recalculates the metric from the link speed and can undo a manual value.
- Connections already open stay on their adapter. Restart the app (browser, game, download manager) after a change.

## Command line

| | |
|---|---|
| `--list` | print the adapters, their metrics and what Windows uses |
| `--dark` / `--light` | force a theme |
| `--snap=<folder>` | save pictures of the window (and a preview with changes waiting) and quit |
| `--apply=<spec> --prefer4=0\|1\|-` | (admin) what Apply runs |
| `--ipset=<adapter> --v4=… --v6=… --dns=… --enc=… --tmpl=…` | (admin) what the IP settings window's Save runs |

Source and build (`build.ps1`, zig cc) are in `Source`. Windows 10/11 x64.

Chipset names come from the network part of the [PCI ID database](https://pci-ids.ucw.cz/) (used under its 3-clause BSD licence), built into `Source\chipsets.txt` by `chipsets.ps1`.

## Licence

[MIT](LICENSE).
