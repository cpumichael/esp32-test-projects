# Wi-Fi setup

## Connecting an LCD demo

1. On first boot the Wi-Fi page opens automatically. To change networks later, swipe **right from the photo** and tap **Set up Wi-Fi**. The page also shows the saved network, connection status, IPv4 address and signal strength at connection time.
2. On a phone or computer, join the displayed `LCD-Setup-xxxxxx` network using the temporary password on the LCD. Stay connected if the phone warns that there is no Internet access.
3. Type the complete **http://** address on the LCD into Safari or Chrome. Enter your 2.4 GHz network name and password, then tap **Save & Connect**. There is no automatic browser redirect.
4. Watch the LCD for the result. The hotspot can move to the router's channel and briefly disconnect the browser. Validation continues on the board. Rejoin the hotspot if necessary. Correct any errors and retry.
5. After **Connected and saved!**, the hotspot closes in six seconds. Reconnect your phone to the home network. Once the board reconnects, open the IP shown on the Wi-Fi page or [lcd-demo.local](http://lcd-demo.local/).

**Cancel setup** restores the saved network before saving begins. Waiting five minutes without a submission also restores it. A failed attempt restarts this interval. Initial setup waits indefinitely. **Forget network** requires a second confirmation, removes only the Wi-Fi record and starts fresh setup. Rebooting uses the last committed record. Router outages only trigger station retries. Use the Wi-Fi page if the router's credentials changed.

## Building and reusing the component

Run `./idf.sh fnk0104b lcd_demo reconfigure build` when upgrading an existing checkout. The LCD demo enables `CONFIG_WIFI_RUNTIME_SETUP=y` in sdkconfig.defaults. The static Wi-Fi Kconfig fields are disabled. There is no import from old firmware or build-time credentials. Existing private Home Assistant settings are independent and can still be embedded in a local build. For a generic image, build from a clean tree without local secrets, private entities or generated configurations. The PIR app retains static station configuration.

To opt in from another app, include the board and wifi components, enable runtime setup, disable the mDNS console CLI and provide a trusted local way to display the session password. Set `CONFIG_WIFI_SETUP_TIMEOUT_S` to 30–3600 seconds if needed. Register a nonblocking change callback and an optional idempotent service callback before `wifi_start()`. Read `wifi_setup_get()` only in the local UI. Use `wifi_request()` for reconfigure, cancel and locally confirmed forget. A rejected request returns ESP_ERR_INVALID_STATE. Generic station consumers can keep using wifi.h.

## State and ownership

```text
boot ── valid record ──> connecting ── IPv4 ──> online
                            ^                    |
                            +── retry/backoff <──+ link loss
boot without a valid record, local setup or confirmed forget
    └─> starting setup ──> waiting ── submission ──> joining ──> DHCP
                            ^                                  |
                            +── failure or timeout ────────────+
                                                               | verified IP
                            connecting <── success <── saving <─+
waiting / joining / DHCP ── cancel or idle expiry if configured ──> connecting
```

- The lifetime wifi_manager task (priority 5, 7168-byte stack) initializes NVS, the driver, both network interfaces, handlers and the optional power lock. It owns mode changes, credentials, mDNS and both server lifecycles. Initialization failures leave a restart message. Recoverable infrastructure errors retry after ten seconds, preferring the saved network.
- ESP-IDF handlers copy events into a 16-slot queue without waiting. Overflow triggers recovery. A single protected mailbox accepts a local action or a copied candidate. The worker wakes by notification or at its next deadline. Snapshot and mailbox locks never span I/O. The UI alone draws and handles touch.
- During setup the AP runs DHCP. Validation adds a station for up to 30 seconds. A new event-loop marker separates attempts. Saving requires matching association, current BSSID and a nonzero station IPv4 event matching the live interface. Cancel and entry to saving are serialized. No Internet or HA check is required.
- Normal mode uses STA only. Retries back off from one to 60 seconds. On IPv4 acquisition the manager starts mDNS and calls the application to start HTTP and HA. On disconnect it tears those services down before allowing an AP. The HA command worker survives socket replacement. The new client authenticates and resubscribes. The LCD blocks screenshots of private frames until a replacement frame is published.
- Setup holds a no-light-sleep lock when PM is enabled, disables station modem sleep during validation and keeps the setup display available. On exit the manager releases the lock and applies the latest requested modem policy. CPU scaling remains under the application's power policy.

## Storage and access boundaries

The driver uses RAM storage. NVS namespace `wifi`, key `credentials`, stores a 99-byte blob. Bytes 0–2 hold version 1, SSID length and password length. Offsets 3 and 35 hold zero-padded fields of 32 and 64 bytes. Names use 1–32 bytes without ASCII controls. The LCD substitutes question marks for non-ASCII bytes. WPA2 Personal passwords use 8–63 printable ASCII characters or 64 hex digits. Open and enterprise networks are unsupported. Invalid records trigger setup. Storage errors never trigger a partition erase. Unchanged values skip writes. Only a validated replacement is written and success requires commit.

The temporary server binds to the AP interface on port 80. It stops before normal HTTP starts.

| Request | Purpose |
|---|---|
| GET / or /provision | Embedded page with no external dependencies |
| GET /provision/status | Fixed message, ready/done flags and session token in X-Setup-Token |
| POST /provision/credentials | URL-encoded ssid then password, at most 320 bytes. Returns 202 when queued or 409 while busy |

Requests require the displayed numeric host and no query string. POST also checks Origin and a random 128-bit session token. Bad forms return 400 and failed authorization returns 403. Status never echoes input. The portal has no operational routes. Normal service has no provisioning routes.

The LCD is the physical trust boundary. Each session generates a 16-character WPA2 password from the hardware RNG with the radio active. Anyone who sees it can join and submit a network. HTTP has **no end-to-end TLS protection**. Use a trusted phone in a private location. Avoid sharing screen photos, firmware or memory dumps. The current build stores plaintext in NVS. Forgetting a key does not guarantee physical erasure of old flash pages or legacy driver data. For production, plan an encrypted NVS migration with a protected key partition and flash encryption, or a supported HMAC key scheme. Review key provisioning and recovery before changing eFuses. This feature changes no security fuses. A future version could add QR entry and authenticated transport.

## Validation

Run `tools/test_wifi.sh` for parsing, record boundaries and transition guards. Run `tools/test_ha.sh`, `tools/test_ui.sh`, `tools/test_settings.sh`, `tools/test_sysstats.sh` and `./idf.sh all build` for regressions. Host tests cannot exercise the real driver, flash or AP isolation.

### Hardware checklist

- [ ] Boot without a record, compare the hotspot to the LCD, join from iPhone or Mac, open the displayed URL, save a test network, verify station IP, AP shutdown, HA subscriptions and automatic reconnection after power cycling.
- [ ] Try a wrong password, unknown SSID, maximum-length credentials, disabled DHCP, malformed and oversized forms and simultaneous submissions. Disconnect the browser during validation and use a router on a different channel. Inject an NVS failure on a test unit if practical. Verify retry and recovery of the previously saved network.
- [ ] Reconfigure, cancel, let setup expire, then replace successfully. Reboot while waiting, during validation and after commit. Disable and restore the router and check no hotspot appears. Confirm forget leaves brightness and power settings intact.
- [ ] Check for fresh session passwords, no credentials in logs or HTTP responses, no provisioning routes over the LAN even during validation, no operational endpoints on the AP, no private screenshot after reconnect and rejection of foreign origins and stale tokens.
- [ ] Exercise widgets, swipe and touch, screenshots, HA controls and WebSocket recovery. Check CPU scaling and light sleep before, during and after setup. Compare free and minimum heap, task counts and stack high-water marks via /api/stats before and after repeated cycles. Check for leaks and duplicated tasks.
