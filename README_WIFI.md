
## WiFi firmware

The Pi 4 and Pi 5's WiFi chip (CYW43455) needs firmware that is under the Cypress/Infineon licence, so it isn't in
this repository.  Run `make wifi-firmware` in `rpibaremetalos/` once: it downloads a pinned copy into
`rpibaremetalos/wifi-firmware/` and checks it, and every build after that puts it in `/firmware` on the boot partition
(`image/firmware/` and `sd.img`).  Copy `image/firmware/` to the SD card's boot partition with the rest of `image/`.
At the CLI, `wifi start` (or `wifi start GB`, with a country code) loads it, and `wifi scan` lists the networks in range.

`wifi join <ssid> [passphrase] [band 2.4|5]` joins an open or WPA2-PSK network (quote either if it has spaces), and
`wifi leave` leaves it.  A network joined is joined again whenever the link drops or the driver restarts, until
`wifi leave`.  A join takes the strongest access point of that name; with `band`, the strongest on that band, and
only that band, rejoins included.  `wifi band 5` makes joins that name no band prefer 5 GHz when the network answers
there (`wifi band any` stops it; `wifi band` alone shows it).

Once joined, the network is the `wlan0` interface: it gets an address by DHCP, and `net`, `ping` and `nslookup` work
over it.  `test wifi [PEER] [NAME]` checks all of that against the network joined, pinging PEER (the gateway unless
given; some routers answer no pings) and looking up NAME, then swaps and kills the WiFi driver and the
network service, and checks that the network comes back each time.
`net ipv6 wlan0` turns IPv6 on too: a link-local address, then what the network's router advertises, by SLAAC or
DHCPv6, and `net` shows how it stands.  A link-local address names its interface, as in `ping fe80::1%wlan0`.
`net trace wlan0` captures the ARP, unicast IPv4 and IPv6 frames that follow, and `net trace wlan0 show` lists them,
each as the stack would judge it.  `net blast ADDRESS [SECONDS]` measures sending, with UDP to the host's discard
port, and `net rate wlan0 [SECONDS]` what the interface moves each way while another host sends to it.

To join at boot, put a `wifi.txt` on the boot partition:

```
ssid = My Network
passphrase = my passphrase
country = GB
band = 5
```

Leave out `passphrase` for an open network, `country` for the firmware's default, and `band` (2.4 or 5, the band
preferred, as `wifi band` sets it) for none.  Spaces around a value are
dropped; put it in double quotes to keep them.  The file is plain text on the card, as Raspberry Pi OS's own WiFi
settings are; the kernel keeps the passphrase in memory to join again, and never logs it.

The SD card and the WiFi chip run their buses at high speed, 50 MHz, when the card supports it, and at 25 MHz
otherwise.  If 50 MHz proves unreliable, add `sd_speed=default` (the SD card) or `wifi_speed=default` (the WiFi chip)
to `cmdline.txt` to keep that bus at 25 MHz.  The SD driver also drops to 25 MHz by itself, until it restarts, after
a read or write fails at high speed; and the WiFi driver brings the chip up at 25 MHz if its first try at 50 fails.
`list statistics` shows the SD card's clock as `emmc.bus_clock_khz`, and `wifi status` the WiFi chip's.

