# Implement Wi-Fi Provisioning and Persistent Credentials

## Objective

Implement a self-contained Wi-Fi provisioning subsystem for the existing ESP32-S3 LCD application using ESP-IDF and C.

The application currently uses Wi-Fi credentials supplied through the build configuration. Replace this dependency with runtime provisioning and persistent credential storage using NVS.

The ultimate objective is to produce a generic firmware image that can be installed on multiple devices without recompilation or embedding network credentials into the firmware.

## 1. Review the Existing Architecture

Before implementing anything, review the existing source tree and identify:

- Wi-Fi initialization and connection management.
- ESP-IDF event handlers.
- FreeRTOS tasks, queues, synchronization primitives, and ownership boundaries.
- Existing NVS initialization and persistent settings.
- Existing HTTP server and screenshot functionality.
- LCD widgets, page navigation, and touch event handling.
- Home Assistant connection management and WebSocket lifecycle.
- CPU frequency scaling and power management.
- Build-time configuration and secrets handling.

Integrate the new functionality into the existing architecture. Reuse existing abstractions where appropriate rather than introducing duplicate infrastructure.

Do not introduce unrelated architectural changes.

## 2. Functional Requirements

The device shall support three primary operational scenarios:

1. Initial provisioning when no Wi-Fi credentials are stored.
2. Normal operation using previously stored credentials.
3. Explicit Wi-Fi reconfiguration initiated by the user.

Provisioning shall not require a USB connection, serial console, companion application, firmware rebuild, or Internet access.

## 3. Boot Behavior

At startup:

1. Initialize NVS.
2. Attempt to load previously stored Wi-Fi credentials.
3. Validate the format and version of the stored credentials.
4. If valid credentials exist, initiate normal Wi-Fi station mode.
5. If no valid credentials exist, enter provisioning mode.
6. Once station connectivity is established and an IP address has been acquired, allow normal network-dependent application services to start or reconnect.

A temporary network outage shall not cause the device to erase its credentials or automatically enter provisioning mode.

If a previously configured network is unavailable, continue reconnecting using a bounded retry/backoff strategy. Provide an explicit touchscreen action to enter provisioning mode.

The application UI must remain responsive throughout initialization and connection attempts.

## 4. Provisioning Hotspot

Use the ESP32's native Wi-Fi SoftAP functionality.

When provisioning is activated:

- Generate a unique SSID based on a device identifier, such as the final three bytes of the device MAC address.
- Generate a random, temporary provisioning password.
- Use WPA2-PSK or stronger authentication where supported.
- Start the SoftAP and its DHCP server.
- Start or enable the provisioning HTTP endpoints.
- Display the hotspot connection information on the LCD.

Example:

```text
Wi-Fi Setup

Network:
LCD-Setup-A4F2C1

Password:
82746193

Connect to this network
and open:

http://192.168.4.1

Waiting for connection...
```

The provisioning password shall be generated using an appropriate ESP-IDF random number source with sufficient entropy.

Do not use a universal or hardcoded provisioning password.

A new provisioning session shall generate a new password.

Use the actual configured SoftAP IP address when generating the displayed URL rather than independently hardcoding it in multiple locations.

## 5. Provisioning Web Interface

Provide a lightweight, self-contained HTTP interface served directly by the ESP32.

The interface shall:

- Work with Safari, Chrome, and other modern browsers.
- Be usable from a phone or desktop computer.
- Require no external JavaScript, CSS, fonts, frameworks, or Internet resources.
- Have a clean, responsive layout.
- Accept the target Wi-Fi SSID and password.
- Allow the password to be shown or hidden.
- Provide a Save & Connect action.
- Display connection progress and meaningful error messages.
- Allow the user to retry with corrected credentials.

Suggested endpoints:

```text
GET  /provision
POST /provision/credentials
GET  /provision/status
```

The root URL on the provisioning interface may redirect to `/provision`.

Use an appropriate HTTP request format, such as bounded JSON or form-encoded data.

Do not transmit credentials using URL query parameters.

Use lightweight asynchronous status polling if necessary. Do not introduce WebSockets solely for provisioning unless an existing abstraction makes that simpler.

The initial implementation does not require:

- Captive portal DNS interception.
- Automatic captive portal browser detection.
- Wi-Fi network scanning.
- QR code generation.
- Bluetooth provisioning.
- Enterprise Wi-Fi authentication.

Keep the implementation simple and extensible.

## 6. Credential Validation and Connection Testing

Treat newly submitted credentials as candidate credentials until they have been successfully validated.

The provisioning workflow shall be:

1. Receive and validate the submitted SSID and password.
2. Copy them into bounded, application-owned memory.
3. Submit a credential-validation event to the Wi-Fi manager.
4. Transition to AP+STA mode as necessary.
5. Attempt to connect to the candidate network.
6. Wait asynchronously for the appropriate Wi-Fi and IP events.
7. Upon successful IP acquisition, commit the credentials to NVS.
8. Report successful provisioning to the browser and LCD.
9. Allow a short, bounded opportunity for the browser to retrieve the successful result.
10. Shut down the provisioning interface and SoftAP.
11. Return to normal station-only operation.

Do not block an HTTP request handler while attempting to connect to Wi-Fi.

Do not block the UI task or ESP-IDF event loop.

Handle the following failure conditions:

- Invalid credential format.
- Incorrect password.
- SSID not found.
- Association failure.
- Authentication failure.
- DHCP timeout.
- Connection timeout.
- NVS write failure.
- Unexpected Wi-Fi disconnection.
- User cancellation.
- Repeated or concurrent credential submissions.

Use a bounded validation timeout, initially approximately 30 seconds, configurable through a named constant.

If validation fails, keep provisioning available and allow the user to retry.

If previously valid credentials exist, preserve them until new credentials have been successfully validated and committed.

Account for the ESP32's shared Wi-Fi radio and AP+STA channel behavior. The provisioning client may temporarily disconnect when the station interface changes channels. The provisioning workflow must tolerate this without incorrectly reporting failure or losing transaction state.

Successful Wi-Fi provisioning shall not depend on Home Assistant availability or external Internet connectivity.

## 7. Persistent Credential Storage

Use ESP-IDF NVS for persistent credential storage.

Prefer explicit application ownership of credential persistence over implicit Wi-Fi driver persistence.

Configure the Wi-Fi driver with:

```c
esp_wifi_set_storage(WIFI_STORAGE_RAM);
```

Store the application-managed credentials as a single versioned NVS record rather than independently updating the SSID and password.

Suggested logical representation:

```c
typedef struct {
    uint32_t version;
    char ssid[33];
    char password[65];
} wifi_credentials_t;
```

Adapt this representation to the actual application architecture and ESP-IDF credential requirements.

Define explicit serialization and validation rules. Do not assume a compiler-dependent structure layout is a permanent storage format without documenting that decision.

Suggested NVS namespace and key:

```text
Namespace: wifi
Key:       credentials
```

Implement operations equivalent to:

```c
esp_err_t wifi_credentials_load(wifi_credentials_t *credentials);

esp_err_t wifi_credentials_save(
    const wifi_credentials_t *credentials);

esp_err_t wifi_credentials_erase(void);
```

Requirements:

- Handle missing credentials as a normal initial condition.
- Detect malformed or unsupported credential records.
- Correctly handle maximum-length SSIDs and passwords.
- Correctly handle null termination and ESP-IDF's fixed-length configuration fields.
- Support open networks if explicitly intended by the user.
- Reject unsupported credential formats without silently truncating them.
- Check all relevant NVS return values.
- Explicitly commit successful updates.
- Never report successful persistence before NVS commit succeeds.
- Avoid unnecessary flash writes.
- Do not rewrite credentials on every boot or successful reconnect.
- Do not erase unrelated NVS settings.
- Preserve the previous valid configuration if candidate validation fails.

Review existing NVS initialization and recovery behavior. Do not introduce a destructive whole-partition erase as a routine Wi-Fi credential recovery mechanism.

Ensure that existing settings, including display brightness, remain intact.

## 8. Event-Driven Wi-Fi Manager

Implement Wi-Fi management using an explicit event-driven state machine.

Suggested states:

```c
typedef enum {
    WIFI_STATE_UNCONFIGURED,
    WIFI_STATE_PROVISIONING,
    WIFI_STATE_VALIDATING,
    WIFI_STATE_CONNECTING,
    WIFI_STATE_CONNECTED,
    WIFI_STATE_RECONNECTING,
    WIFI_STATE_ERROR
} wifi_state_t;
```

These names and exact state boundaries are illustrative. Adapt them to the existing codebase.

Relevant events may include:

```text
BOOT
CREDENTIALS_LOADED
CREDENTIALS_MISSING
ENTER_PROVISIONING
CANCEL_PROVISIONING
CREDENTIALS_SUBMITTED
STA_CONNECTED
STA_DISCONNECTED
STA_GOT_IP
VALIDATION_TIMEOUT
CREDENTIALS_COMMITTED
PERSISTENCE_FAILED
RECONNECT_TIMEOUT
FORGET_NETWORK
```

Establish a single logical owner for:

- Wi-Fi operating mode.
- Active credentials.
- Candidate credentials.
- Connection attempts.
- Provisioning session lifecycle.
- Retry and timeout handling.
- Persistent credential updates.
- Connectivity state transitions.

Other subsystems shall communicate with this owner through the application's established event or message-passing infrastructure.

ESP-IDF event handlers should publish or enqueue events and return promptly.

Do not perform lengthy operations, UI rendering, blocking waits, or nested event loops inside event callbacks.

Use existing FreeRTOS primitives where appropriate. Do not create additional tasks merely to avoid establishing clear ownership.

Document all state transitions and the events that cause them.

Account for delayed or stale Wi-Fi events from previous connection attempts. An event associated with an earlier attempt must not accidentally validate a later candidate configuration.

## 9. LCD User Interface

Add Wi-Fi configuration functionality using the existing widget framework and navigation architecture.

The Wi-Fi configuration page should display:

- Current Wi-Fi connection status.
- Connected SSID.
- Current IP address.
- Signal strength, if readily available.
- Wi-Fi reconfiguration action.
- Forget Network action.

During provisioning, display:

- Temporary hotspot SSID.
- Temporary hotspot password.
- Provisioning URL.
- Current provisioning status.
- Connection validation progress.
- Meaningful failure information.
- Cancel action when applicable.

Example states:

```text
Waiting for configuration...
Credentials received...
Connecting to network...
Acquiring IP address...
Saving configuration...
Connected successfully.
Authentication failed. Please retry.
```

Do not display the stored home-network password on the LCD.

The UI shall receive state-change notifications through the existing event-driven architecture.

Do not introduce:

- Nested touch polling loops.
- Blocking Wi-Fi connection calls from UI handlers.
- Direct Wi-Fi driver manipulation from rendering code.
- Long delays within the UI task.
- Unnecessary periodic polling.

Touch, gestures, page navigation, and display rendering must remain responsive while provisioning and connecting.

Keep the visual presentation consistent with the existing application.

## 10. Reconfiguration and Recovery

Provide two distinct actions.

### Reconfigure Wi-Fi

- Enter provisioning mode explicitly.
- Preserve existing stored credentials.
- Allow the user to submit and validate a replacement configuration.
- Restore the previous configuration if provisioning is cancelled.
- Do not overwrite stored credentials until the replacement has been validated and committed.

### Forget Network

- Require explicit user confirmation.
- Erase only the application-owned Wi-Fi credential record.
- Disconnect from the current network.
- Enter provisioning mode.
- Preserve all unrelated application settings.

Do not require a firmware reflash or factory reset to recover from incorrect or obsolete credentials.

For an already configured device, implement a configurable, bounded provisioning inactivity timeout. If the user does not complete provisioning, restore normal operation using the previous credentials.

An unconfigured device may remain in provisioning mode until configured.

## 11. Home Assistant Integration

Preserve existing Home Assistant functionality.

During Wi-Fi provisioning or loss of station connectivity:

- Suspend or disconnect network-dependent Home Assistant operations cleanly.
- Avoid tight reconnect loops.
- Avoid unnecessary HTTP or WebSocket requests when connectivity is unavailable.
- Ensure existing service request timeouts remain bounded.

After normal network connectivity has been restored:

- Allow the Home Assistant client to reconnect automatically.
- Reestablish required WebSocket subscriptions.
- Refresh entity state as necessary.
- Resume normal application operation.

Use the existing Home Assistant connection lifecycle where possible.

Do not make the Wi-Fi manager responsible for Home Assistant protocol details.

Wi-Fi connectivity and Home Assistant connectivity are separate states and must be treated accordingly.

Do not broaden this task into provisioning the Home Assistant URL or access token. Those may be addressed separately in the future.

## 12. HTTP Server Integration

Review the existing HTTP server implementation, including screenshot endpoints and diagnostics.

Reuse the existing HTTP server infrastructure where reasonable, but maintain a clear security boundary between provisioning and operational services.

During provisioning:

- Restrict provisioning endpoints to the SoftAP interface or otherwise enforce an equivalent access boundary.
- Do not expose screenshot, diagnostic, Home Assistant control, or other operational endpoints to provisioning clients.
- Do not expose the provisioning interface to normal LAN clients.
- Reject credential submissions when no provisioning session is active.

Do not assume that different URL paths or TCP ports alone provide network interface isolation.

If the existing HTTP server cannot safely support both interfaces, use a separate provisioning server or explicitly suspend operational HTTP services during provisioning.

Document the selected approach.

When provisioning ends, stop the provisioning server or unregister and disable all provisioning endpoints.

Avoid HTTP server lifecycle races and resource leaks.

## 13. Security Requirements

Treat Wi-Fi credentials as secrets.

The implementation shall:

- Never log Wi-Fi passwords.
- Never return stored Wi-Fi passwords through HTTP endpoints.
- Never include passwords in diagnostic output.
- Never expose credentials through URL query parameters.
- Avoid retaining unnecessary plaintext credential copies.
- Clear temporary credential buffers using a mechanism that cannot be optimized away where practical.
- Bound and validate all incoming HTTP request sizes.
- Reject malformed and oversized input.
- Escape user-controlled values before incorporating them into HTML.
- Reject concurrent credential updates or serialize them explicitly.
- Prevent unauthenticated cross-origin credential submissions.
- Disable the provisioning interface outside active provisioning sessions.

The temporary provisioning password may be displayed on the LCD because physical access is part of the provisioning authorization model.

Use a per-session authorization or anti-CSRF mechanism as appropriate for the provisioning HTTP interface.

Document the security limitations of serving HTTP over a WPA2-protected local hotspot. Do not describe this as equivalent to application-layer TLS.

Review ESP-IDF NVS encryption and flash encryption support.

Do not enable irreversible eFuse or production security settings as part of this implementation without explicit authorization.

Document how stored credentials are protected with the current device configuration and what additional configuration would be required for encrypted storage.

## 14. Power Management

Integrate with existing CPU frequency scaling, display sleep, and power-management behavior.

While provisioning:

- Ensure the user can see the provisioning credentials.
- Ensure touch remains responsive.
- Prevent sleep behavior from disrupting the provisioning network.
- Avoid incompatible Wi-Fi power-saving configurations.
- Use explicit power-management constraints or locks only when required.
- Release all temporary constraints when provisioning completes or is cancelled.

After provisioning, restore the existing normal power-management policy.

Do not permanently increase the CPU frequency or disable existing power-saving functionality.

Avoid busy-waiting and unnecessary periodic wakeups.

## 15. Build Configuration and Migration

Remove the requirement to compile the home Wi-Fi SSID and password into the firmware.

Review:

- `sdkconfig`
- `sdkconfig.defaults`
- `secrets.defaults`
- Kconfig definitions.
- Build scripts.
- Generated configuration headers.
- Existing test scripts.
- Documentation.

The generic firmware must build successfully without home-network Wi-Fi credentials.

Do not silently erase or modify existing Home Assistant secrets.

If migration from existing build-time Wi-Fi credentials is supported, make it explicit, optional, and documented.

The normal production build must not embed Wi-Fi credentials.

Do not print secrets in build output or provisioning test output.

## 16. Code Organization

Prefer cohesive modules with well-defined responsibilities.

A possible organization is:

```text
wifi/
    wifi_manager.c
    wifi_manager.h
    wifi_credentials.c
    wifi_credentials.h
    wifi_provisioning.c
    wifi_provisioning.h

ui/
    page_wifi_setup.c
    page_wifi_setup.h
```

Adapt this organization to the existing source tree.

Responsibilities:

- `wifi_manager`: Wi-Fi driver ownership, connection lifecycle, state machine, and event handling.
- `wifi_credentials`: Persistent storage, serialization, validation, and credential lifecycle.
- `wifi_provisioning`: SoftAP provisioning interface, HTTP endpoints, and request handling.
- `page_wifi_setup`: LCD presentation and user-generated configuration events.

Avoid unnecessary abstraction, excessive fragmentation, or duplicate APIs.

Follow existing project naming, formatting, logging, and error-handling conventions.

## 17. Concurrency and Resource Ownership

Concurrency correctness is a primary requirement.

For every new task, queue, timer, event handler, HTTP server, and dynamically allocated object, establish:

- Its owner.
- Its initialization sequence.
- Its lifetime.
- Its shutdown sequence.
- Its synchronization requirements.
- Its failure and recovery behavior.

Ensure credential messages have clear memory ownership. Do not enqueue pointers to temporary stack buffers or HTTP request memory.

Keep locks narrowly scoped. Do not hold locks across blocking network calls or callbacks.

Do not introduce:

- Busy-wait loops.
- Unbounded retries.
- Unbounded queues.
- Unbounded memory allocation.
- Nested polling loops.
- Cross-task UI mutations.
- Shared mutable state without explicit synchronization.
- Task deletion as an ordinary state transition.

Handle queue submission failures explicitly.

Provisioning, Wi-Fi reconnects, HTTP activity, Home Assistant communication, and LCD interactions must coexist without deadlocks, starvation, or loss of UI responsiveness.

## 18. Observability

Add concise, structured diagnostic logging for:

- Wi-Fi state transitions.
- Credential record loading results.
- Provisioning session start and stop.
- Candidate connection attempts.
- Association and authentication failures.
- IP acquisition.
- Credential persistence success or failure.
- Retry and backoff behavior.
- HTTP server lifecycle.
- Home Assistant connectivity transitions.

Never log credential contents.

Where appropriate, integrate Wi-Fi provisioning state into the existing system diagnostics without exposing secrets.

Avoid repetitive logs during prolonged network outages.

## 19. Testing

Add automated tests where the existing architecture supports them.

Test pure credential validation, serialization, state transitions, and request parsing independently of physical hardware where practical.

Provide a hardware validation checklist covering at least:

### Initial provisioning

- Boot with no stored credentials.
- Verify that the provisioning hotspot starts.
- Verify that the LCD displays the correct hotspot information.
- Connect from an iPhone or Mac.
- Open the provisioning webpage.
- Submit valid credentials.
- Verify successful station connectivity.
- Verify that the provisioning hotspot shuts down.
- Verify that Home Assistant reconnects.
- Reboot and verify automatic connection without provisioning.

### Failure handling

- Submit an incorrect Wi-Fi password.
- Submit a nonexistent SSID.
- Submit malformed and oversized requests.
- Submit maximum-length supported credentials.
- Simulate DHCP failure.
- Disconnect the provisioning browser during validation.
- Attempt concurrent submissions.
- Exercise AP+STA channel changes.
- Simulate NVS persistence failure where practical.
- Verify that failures do not overwrite previously valid credentials.

### Recovery

- Reconfigure an already configured device.
- Cancel reconfiguration.
- Allow reconfiguration to time out.
- Forget the network.
- Reboot during provisioning.
- Reboot during credential validation.
- Reboot after successful credential persistence.
- Disable and restore the home access point.
- Verify that a temporary network outage does not start the provisioning hotspot.

### Security

- Verify that passwords are absent from logs.
- Verify that stored passwords cannot be retrieved through HTTP.
- Verify that provisioning endpoints are inaccessible from the normal LAN.
- Verify that operational HTTP endpoints are inaccessible from provisioning clients.
- Verify that the hotspot is disabled during normal operation.
- Verify that a new provisioning session generates a new temporary password.

### Regression

- Existing LCD widgets and rendering.
- Touch responsiveness and swipe navigation.
- Screenshot HTTP functionality during normal operation.
- Home Assistant WebSocket reconnection.
- Existing Home Assistant controls.
- Persistent display brightness.
- CPU frequency scaling.
- Existing light-sleep and power-management behavior.
- Repeated provisioning and reconnection cycles.
- Free heap, minimum free heap, task stack high-water marks, and resource stability.

Measure resource usage before and after the change where practical.

Distinguish automated test results from hardware tests that still require manual execution.

## 20. Documentation

Create or update a Markdown document describing:

- Wi-Fi provisioning architecture.
- State machine and state transitions.
- Task and resource ownership.
- Credential storage format.
- NVS namespace and key.
- HTTP endpoints and access boundaries.
- Security model and limitations.
- Provisioning workflow.
- Reconfiguration and recovery workflow.
- Build configuration changes.
- Power-management interaction.
- Test procedures.
- Known limitations and future improvements.

Include a state transition diagram where useful.

## 21. Acceptance Criteria

The implementation is complete when:

- A generic firmware image builds without embedded Wi-Fi credentials.
- An unconfigured device starts a secure temporary Wi-Fi hotspot.
- The LCD provides sufficient information to configure the device.
- A user can configure Wi-Fi using a standard browser.
- Credentials are validated before being persisted.
- Credentials survive reboot and power loss after a successful commit.
- Invalid replacement credentials do not destroy an existing valid configuration.
- Normal operation uses station-only Wi-Fi mode.
- Provisioning is inaccessible during normal operation.
- Network outages do not erase credentials or expose provisioning services.
- Wi-Fi reconfiguration is available through the LCD.
- Existing Home Assistant functionality continues to work.
- Existing application settings remain intact.
- UI responsiveness is maintained.
- No credential contents appear in logs or diagnostics.
- Resource usage remains stable across repeated provisioning cycles.
- Existing tests pass and the project builds successfully.
- Architecture and operational documentation are updated.

## 22. Implementation Approach

Proceed in logical, independently reviewable stages:

1. Review existing architecture and establish ownership boundaries.
2. Implement persistent credential storage.
3. Integrate persistent credentials into normal Wi-Fi startup.
4. Implement the Wi-Fi manager state machine and recovery behavior.
5. Implement SoftAP provisioning and the HTTP interface.
6. Implement LCD provisioning and configuration pages.
7. Integrate Home Assistant lifecycle and power management.
8. Add security hardening, tests, and documentation.
9. Build and perform available regression tests.
10. Review the complete implementation for correctness, concurrency, resource ownership, and security.

Do not stop after producing a design proposal. Implement the functionality.

Prefer simple, maintainable C code using native ESP-IDF capabilities. Avoid unnecessary dependencies and frameworks.

Do not perform unrelated refactoring or modify unrelated application behavior.

At completion, provide:

- Summary of architectural decisions.
- Files added and modified.
- State machine description.
- Task and resource ownership summary.
- Build and test results.
- Hardware tests that remain outstanding.
- Security considerations and known limitations.
- Any deviations from these requirements and the rationale for them.

Do not claim hardware verification or successful runtime behavior unless it has actually been observed.

