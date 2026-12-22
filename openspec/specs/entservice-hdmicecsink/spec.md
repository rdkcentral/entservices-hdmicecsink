# entservice-hdmicecsink Specification

## Purpose

Defines the behavior of the `org.rdk.HdmiCecSink` Thunder plugin, which lets a TV (HDMI-CEC sink) discover and control connected CEC devices, route audio over ARC, and report CEC events to JSON-RPC clients.

## Overview

The `org.rdk.HdmiCecSink` plugin lets a TV (HDMI-CEC sink) discover and control connected CEC devices, route audio over ARC, and report CEC events to JSON-RPC clients. It is active only on TV-profile devices.

## Description

The plugin registers with callsign `org.rdk.HdmiCecSink`, requires the `Platform` precondition, does not autostart, and runs its implementation out-of-process. CEC initialization is deferred until the DeviceSettings plugin is activated; it then reads the power state, starts CEC if the persisted `cecEnabled` setting is true, and applies the UserSettings presentation language as the menu language.

While CEC is enabled the plugin tracks devices on the CEC network, the active source and route, ARC state, audio status, and key events, and exposes them through 26 JSON-RPC methods and 20 notifications. User-facing settings (`cecEnabled`, `cecOTPEnabled`, `cecOSDName`, `cecVendorId`) persist in `/opt/persistent/ds/cecData_2.json`. The detailed, testable behavior is stated in the Requirements section.

## Requirements

### Requirement: Plugin identity and activation
The plugin SHALL register with callsign `org.rdk.HdmiCecSink`, require the `Platform` precondition, not autostart, and run its implementation out-of-process. Activation SHALL fail with the message "Not supported" on devices whose RDK profile is not a TV.

#### Scenario: Activation on a TV profile
- **WHEN** the plugin is activated on a TV profile device
- **THEN** the implementation is started out-of-process and the JSON-RPC methods and notifications become available

#### Scenario: Activation on a non-TV profile
- **WHEN** the plugin is activated and the RDK profile is STB or cannot be determined
- **THEN** activation returns "Not supported" and no methods are registered

#### Scenario: Implementation cannot be created
- **WHEN** the out-of-process implementation cannot be obtained within 5 seconds
- **THEN** activation fails with "Unable to get HdmiCecSinkImplementation object"

### Requirement: Deactivation
On deactivation the plugin SHALL disable CEC if it is enabled (through `setEnabled`, so the persisted `cecEnabled` value becomes false), unregister its notifications, and terminate the implementation process.

#### Scenario: Deactivate while CEC is enabled
- **WHEN** the plugin is deactivated while CEC is enabled
- **THEN** CEC is turned off, `cecEnabled` is persisted as false, and the implementation process is terminated

#### Scenario: Implementation process dies
- **WHEN** the implementation process terminates unexpectedly
- **THEN** the plugin is deactivated with a failure reason

### Requirement: Deferred start until DeviceSettings is ready
The plugin SHALL complete CEC initialization only after the DeviceSettings plugin is activated. Initialization SHALL read the current power state, start CEC if the persisted enabled setting is true, and apply the UserSettings presentation language as the menu language.

#### Scenario: DeviceSettings activates after the plugin
- **WHEN** the DeviceSettings plugin becomes active
- **THEN** HDMI-In hot-plug notifications are registered and initialization runs once

#### Scenario: Persisted setting is enabled
- **WHEN** initialization runs and the persisted `cecEnabled` value is true
- **THEN** CEC is enabled and `reportCecEnabledEvent` is sent with "true"

#### Scenario: Persisted setting is disabled
- **WHEN** initialization runs and the persisted `cecEnabled` value is false
- **THEN** CEC remains disabled and no CEC traffic is sent

### Requirement: Persisted settings
The plugin SHALL persist `cecEnabled`, `cecOTPEnabled`, `cecOSDName` and `cecVendorId` in `/opt/persistent/ds/cecData_2.json`. Missing keys or a missing file SHALL be created with defaults: enabled true, OTP enabled true, OSD name "TV Box", vendor ID 0x0019FB.

#### Scenario: First boot without a settings file
- **WHEN** the plugin starts and the settings file does not exist
- **THEN** the file is created with the default values and CEC is enabled

#### Scenario: Settings file missing some keys
- **WHEN** the file exists but lacks one or more keys
- **THEN** the missing keys are added with default values and existing values are kept

### Requirement: Enable and disable CEC
`setEnabled` SHALL persist the new value when it differs from the current one, then enable or disable CEC. Enabling SHALL allocate a TV logical address, start device polling, and send `reportCecEnabledEvent`. Disabling SHALL stop ARC first. `getEnabled` SHALL return the current state. Both SHALL return `success` true.

#### Scenario: Enable CEC
- **WHEN** a client calls `setEnabled` with `enabled` true while CEC is disabled
- **THEN** CEC starts, `reportCecEnabledEvent` is sent with `cecEnable` "true", and the result is `{"success": true}`

#### Scenario: Enable when already enabled
- **WHEN** a client calls `setEnabled` with `enabled` true while CEC is enabled
- **THEN** nothing changes and the result is `{"success": true}`

#### Scenario: Disable CEC with ARC active
- **WHEN** a client calls `setEnabled` with `enabled` false while ARC is initiated
- **THEN** ARC is terminated before CEC stops

### Requirement: Device discovery and tracking
While CEC is enabled the plugin SHALL ping CEC addresses, add responding devices, remove devices that stop responding or whose HDMI port is unplugged, and request each new device's physical address, CEC version, vendor ID, OSD name and power status. It SHALL refresh power status roughly every 60 seconds.

#### Scenario: New device responds
- **WHEN** a device answers a poll
- **THEN** `onDeviceAdded` is sent with its logical address, and `onDeviceInfoUpdated` is sent as its details are learned

#### Scenario: Device disappears
- **WHEN** a known device stops responding or its HDMI port is unplugged
- **THEN** `onDeviceRemoved` is sent with its logical address

#### Scenario: Audio device added or removed
- **WHEN** the device added or removed is an audio system
- **THEN** `reportAudioDeviceConnectedStatus` is sent with status "success" and `audioDeviceConnected` "true" or "false"

### Requirement: Get device list
`getDeviceList` SHALL return the number of known devices and, for each present device other than the TV itself, its logical address, physical address, device type, CEC version, OSD name, vendor ID, power status and HDMI port number. The port number SHALL be "-1" when the device is not on a connected HDMI-In port. `success` SHALL be true.

#### Scenario: Devices connected
- **WHEN** a client calls `getDeviceList` with two devices present
- **THEN** `numberofdevices` is 2 and `deviceList` has two entries with `portNumber` set to the HDMI port or "-1"

#### Scenario: No devices
- **WHEN** a client calls `getDeviceList` with no devices present
- **THEN** `numberofdevices` is 0 and `deviceList` is empty

### Requirement: Get active source
`getActiveSource` SHALL return `available` true with the active source's logical address, physical address, device type, CEC version, OSD name, vendor ID, power status and port when an active source is known. The port SHALL be "HDMI<n>" with n = first physical-address digit minus 1, or "TV" when that digit is 0. Otherwise `available` SHALL be false. `success` SHALL be true.

#### Scenario: Active source on HDMI
- **WHEN** the active source has physical address 1.0.0.0
- **THEN** `available` is true and `port` is "HDMI0"

#### Scenario: TV is the active source
- **WHEN** the active source has first physical-address digit 0
- **THEN** `port` is "TV"

#### Scenario: No active source
- **WHEN** no active source is known, for example after the TV enters standby
- **THEN** `available` is false

### Requirement: Active source change notifications
The plugin SHALL send `onActiveSourceChange` with logical and physical address when a new active source is announced, and `onInActiveSource` when a source reports it is no longer active. If the TV is in standby and a present source sends Active Source, Image View On or Text View On, `onWakeupFromStandby` SHALL be sent.

#### Scenario: Source becomes active
- **WHEN** a device broadcasts Active Source
- **THEN** `onActiveSourceChange` is sent with its logical and physical address

#### Scenario: Wake from standby
- **WHEN** the TV is in standby and a present device sends Image View On
- **THEN** `onWakeupFromStandby` is sent before `onImageViewOnMsg`

#### Scenario: Text View On
- **WHEN** a present device sends Text View On
- **THEN** `onTextViewOnMsg` is sent with its logical address

### Requirement: Get active route
`getActiveRoute` SHALL return `available` true, the route `length`, a `pathList` of logical address, physical address, device type, vendor ID and OSD name per hop, and `ActiveRoute` as text such as "4(STB)-->HDMI0". If the TV itself is active, `ActiveRoute` SHALL be "TV" with `available` true. Otherwise `available` SHALL be false. `success` SHALL be true.

#### Scenario: Source behind the TV
- **WHEN** the active source is a playback device on an HDMI port
- **THEN** `available` is true and `pathList` lists the devices from source to TV

#### Scenario: TV is active
- **WHEN** the TV is the active source
- **THEN** `available` is true and `ActiveRoute` is "TV"

#### Scenario: No route
- **WHEN** there is no active source
- **THEN** `available` is false

### Requirement: Set active source and request active source
`setActiveSource` SHALL announce the TV as the active source (physical address 0.0.0.0). `requestActiveSource` SHALL ask the network which device is active. Both SHALL return `success` true.

#### Scenario: TV switches to an internal source
- **WHEN** a client calls `setActiveSource`
- **THEN** the TV is announced as active source and the result is `{"success": true}`

#### Scenario: Request active source
- **WHEN** a client calls `requestActiveSource`
- **THEN** a Request Active Source message is sent and the result is `{"success": true}`

### Requirement: Set active path
`setActivePath` SHALL send Set Stream Path for the given physical address string so that the source becomes active, waking it if in standby. It SHALL return `success` true.

#### Scenario: Select a source
- **WHEN** a client calls `setActivePath` with `activePath` "1.0.0.0"
- **THEN** Set Stream Path is sent for 1.0.0.0 and the result is `{"success": true}`

### Requirement: Routing change
`setRoutingChange` SHALL accept `oldPort` and `newPort` only when each contains "HDMI" or "TV". In that case it SHALL update routing and return `success` true. Otherwise it SHALL return `success` false with no error code.

#### Scenario: Valid ports
- **WHEN** a client calls `setRoutingChange` with `oldPort` "TV" and `newPort` "HDMI1"
- **THEN** routing is updated and `success` is true

#### Scenario: Invalid port name
- **WHEN** a client calls `setRoutingChange` with `newPort` "USB1"
- **THEN** routing is not changed and `success` is false

### Requirement: OSD name
`setOSDName` SHALL store the name and persist it, and `getOSDName` SHALL return the current name. Both SHALL return `success` true.

#### Scenario: Set and read back
- **WHEN** a client calls `setOSDName` with "Living Room TV" and then `getOSDName`
- **THEN** `name` is "Living Room TV" and it is retained after a restart

### Requirement: Vendor ID
`setVendorId` SHALL parse the value as hexadecimal, persist it, and use it for the TV's CEC vendor ID. An unparsable value SHALL be replaced by 0x0019FB. `getVendorId` SHALL return the current ID as text. Both SHALL return `success` true.

#### Scenario: Valid vendor ID
- **WHEN** a client calls `setVendorId` with "0x0019FB"
- **THEN** the vendor ID is stored and persisted and `success` is true

#### Scenario: Invalid vendor ID
- **WHEN** a client calls `setVendorId` with "xyz"
- **THEN** the default 0x0019FB is used and `success` is true

### Requirement: Menu language
`setMenuLanguage` SHALL update the current language and broadcast Set Menu Language, returning `success` true. When the UserSettings presentation language changes, the plugin SHALL convert it to ISO 639-2 (defaulting to "eng" when unknown) and broadcast it the same way.

#### Scenario: Language set by client
- **WHEN** a client calls `setMenuLanguage` with "fra"
- **THEN** Set Menu Language "fra" is broadcast

#### Scenario: Presentation language changes
- **WHEN** UserSettings reports the presentation language "en-US"
- **THEN** Set Menu Language "eng" is broadcast

### Requirement: Audio Return Channel routing
`setupARCRouting` with `enabled` true SHALL request ARC initiation, and with false SHALL request termination. It SHALL return `success` true, and do nothing when CEC is disabled. The outcome SHALL be reported with `arcInitiationEvent` or `arcTerminationEvent` carrying "success" or "failure", where "failure" is sent if the state change does not complete within 4 seconds.

#### Scenario: ARC starts
- **WHEN** a client calls `setupARCRouting` with `enabled` true and the audio device completes initiation
- **THEN** `arcInitiationEvent` is sent with status "success"

#### Scenario: ARC start times out
- **WHEN** ARC initiation does not complete within 4 seconds
- **THEN** `arcInitiationEvent` is sent with status "failure" and the ARC state returns to terminated

#### Scenario: ARC stopped
- **WHEN** a client calls `setupARCRouting` with `enabled` false while ARC is active
- **THEN** `arcTerminationEvent` is sent with status "success"

### Requirement: ARC stops on power-off, unplug and audio mode off
The plugin SHALL terminate ARC when the device leaves the ON power state and when the audio device reports System Audio Mode off while ARC is initiated. When the ARC HDMI port is unplugged it SHALL reset the ARC state to terminated.

#### Scenario: TV enters standby with ARC active
- **WHEN** the power state changes from ON to standby while ARC is initiating or initiated
- **THEN** ARC termination is started

#### Scenario: Audio device turns system audio mode off
- **WHEN** the audio device sends Set System Audio Mode off while ARC is initiated
- **THEN** ARC termination is started and `setSystemAudioModeEvent` is sent

### Requirement: System audio mode and audio status
The plugin SHALL send `setSystemAudioModeEvent` when Set System Audio Mode is received, but suppress the "on" event while the TV is not powered on. `sendGetAudioStatusMessage` SHALL send Give Audio Status; the reply SHALL be reported with `reportAudioStatusEvent` (mute status, volume level). `sendAudioDevicePowerOnMessage` SHALL request system audio mode from the audio device. These methods SHALL return `success` true.

#### Scenario: Audio status reply
- **WHEN** the audio device sends Report Audio Status
- **THEN** `reportAudioStatusEvent` is sent with `muteStatus` and `volumeLevel`

#### Scenario: System audio mode on while TV in standby
- **WHEN** Set System Audio Mode on is received while the TV is not powered on
- **THEN** no `setSystemAudioModeEvent` is sent

### Requirement: Get audio device connected status
`getAudioDeviceConnectedStatus` SHALL return `connected` true when an audio system device is present on the CEC network, otherwise false, with `success` true.

#### Scenario: Soundbar present
- **WHEN** an audio system device has been discovered
- **THEN** `connected` is true

### Requirement: Audio device power status
`requestAudioDevicePowerStatus` SHALL send Give Device Power Status to the audio system and return `success` true. It SHALL return `ERROR_GENERAL` when CEC is disabled, the connection is unavailable, or no logical address is allocated. The reply SHALL be sent as `reportAudioDevicePowerStatus` with the power status code; a non-off status SHALL be suppressed while the TV is not powered on.

#### Scenario: CEC enabled
- **WHEN** a client calls `requestAudioDevicePowerStatus` with CEC enabled and an address allocated
- **THEN** the request is sent and the result is `{"success": true}`

#### Scenario: CEC disabled
- **WHEN** a client calls `requestAudioDevicePowerStatus` with CEC disabled
- **THEN** the call returns `ERROR_GENERAL`

### Requirement: Short Audio Descriptor
`requestShortAudioDescriptor` SHALL ask the audio system for the Short Audio Descriptors for Enhanced AC-3 and AC-3 and return `success` true. The reply SHALL be sent as `shortAudiodescriptorEvent`.

#### Scenario: Descriptor requested
- **WHEN** a client calls `requestShortAudioDescriptor` and the audio device replies
- **THEN** `shortAudiodescriptorEvent` is sent with the reported descriptors

### Requirement: Remote key forwarding
`sendKeyPressEvent` and `sendUserControlPressed` SHALL queue a User Control Pressed for the given logical address and key code, and `sendUserControlReleased` SHALL queue a User Control Released. `sendKeyPressEvent` SHALL also send a release after the press. All SHALL return `success` true. Only volume up/down, mute, up/down/left/right, select, home, back and digits 0-9 SHALL be forwarded; other key codes SHALL be dropped. Forwarding SHALL pause during deep sleep.

#### Scenario: Supported key
- **WHEN** a client calls `sendKeyPressEvent` with `keyCode` 0x41 (volume up)
- **THEN** User Control Pressed and Released are sent to the logical address

#### Scenario: Unsupported key
- **WHEN** a client calls `sendUserControlPressed` with an unsupported key code
- **THEN** nothing is sent on the CEC bus and the result is `{"success": true}`

#### Scenario: Volume key triggers audio status
- **WHEN** a volume or mute key is forwarded
- **THEN** audio status is requested from the audio device so `reportAudioStatusEvent` can reflect the new state

### Requirement: Remote key notifications
The plugin SHALL send `onKeyPressEvent` with logical address and key code, and `onKeyReleaseEvent` with logical address, when it receives User Control Pressed or Released from another CEC device.

#### Scenario: Key received
- **WHEN** a CEC device sends User Control Pressed for a key
- **THEN** `onKeyPressEvent` is sent with the device's logical address and the key code

### Requirement: Standby messages
`sendStandbyMessage` SHALL broadcast a CEC Standby message and return `success` true, doing nothing if no logical address is allocated. When a device sends Standby, the plugin SHALL send `standbyMessageReceived` with its logical address.

#### Scenario: TV sends standby
- **WHEN** a client calls `sendStandbyMessage` with CEC enabled
- **THEN** Standby is broadcast and the result is `{"success": true}`

#### Scenario: Device goes to standby
- **WHEN** a CEC device sends Standby
- **THEN** `standbyMessageReceived` is sent with its logical address

### Requirement: Latency reporting
`setLatencyInfo` SHALL accept `videoLatency`, `lowLatencyMode`, `audioOutputCompensated` and `audioOutputDelay` as numeric strings and use them for Report Current Latency. It SHALL return `ERROR_BAD_REQUEST` with `success` false when any is empty or not a valid integer. Defaults before any call are video latency 100, flags 3 and audio output delay 100.

#### Scenario: Valid latency values
- **WHEN** a client calls `setLatencyInfo` with "100", "1", "1", "50"
- **THEN** the values are stored and the result is `{"success": true}`

#### Scenario: Non-numeric value
- **WHEN** a client calls `setLatencyInfo` with `videoLatency` "fast"
- **THEN** the call returns `ERROR_BAD_REQUEST` and `success` is false

### Requirement: Feature abort reporting
When a device sends Feature Abort, the plugin SHALL send `reportFeatureAbortEvent` with its logical address, the rejected opcode and the abort reason.

#### Scenario: Device rejects a message
- **WHEN** a device replies Feature Abort for opcode 0x44 with reason 0x01
- **THEN** `reportFeatureAbortEvent` is sent with those values

### Requirement: Print device list
`printDeviceList` SHALL write the known devices and their properties to the log and return `printed` true and `success` true. It is a developer aid.

#### Scenario: Debug print
- **WHEN** a client calls `printDeviceList`
- **THEN** the device list is logged and `printed` and `success` are true

### Requirement: Notification delivery
Each notification described in this spec SHALL be delivered to all subscribed JSON-RPC clients under its lowerCamel event name, such as `onDeviceAdded` or `reportCecEnabledEvent`. The full set is the 20 notifications of the `IHdmiCecSink` interface.

#### Scenario: Subscriber receives event
- **WHEN** a client has registered for `onDeviceAdded` and a device joins
- **THEN** the client receives `onDeviceAdded` with `logicalAddress`

### Requirement: Method response convention
Methods that perform an action SHALL return an object with `success` (bool). Getters SHALL return their values plus `success`. Setters and senders other than those specified above SHALL return `success` true with `ERROR_NONE`, including when CEC is disabled.

#### Scenario: Action while CEC disabled
- **WHEN** a client calls `setActiveSource` while CEC is disabled
- **THEN** the call returns `{"success": true}` without sending any CEC message

## Architecture / Design

High-level component diagram:

```
 JSON-RPC client
      |  methods / notifications
      v
 +----------------------------+
 | HdmiCecSink (plugin)       |   callsign org.rdk.HdmiCecSink
 +-------------+--------------+
               | COM-RPC (out-of-process, 5s timeout)
               v
 +--------------------------------------------------+
 | HdmiCecSinkImplementation                        |
 |  - polling thread    - key forwarding queue      |
 |  - ARC state machine - persisted settings        |
 +------+-----------+-----------+-----------+-------+
        |           |           |           |
        v           v           v           v
  DeviceSettings UserSettings Power Mgr  /opt/persistent/ds/
  (HDMI-In,      (language)   (power     cecData_2.json
   init trigger)              state)
        |
        v
```

Component to code mapping:
- `HdmiCecSink` plugin (JSON-RPC front end, notification forwarding): `plugin/HdmiCecSink.cpp`, `plugin/HdmiCecSink.h`
- `HdmiCecSinkImplementation` (CEC logic, settings, ARC, key queue): `plugin/HdmiCecSinkImplementation.cpp`, `plugin/HdmiCecSinkImplementation.h`
- CEC message handling (`HdmiCecSinkProcessor`, `HdmiCecSinkFrameListener`): `plugin/HdmiCecSinkImplementation.cpp`, `plugin/HdmiCecSinkImplementation.h`
- Plugin configuration: `plugin/HdmiCecSink.config`, `plugin/HdmiCecSink.conf.in`
- Module naming: `plugin/Module.cpp`, `plugin/Module.h`
- DSHelper (COM-RPC helper that links the implementation to the DeviceSettings plugin, provided by entservices-devicesettings and inherited by `HdmiCecSinkImplementation`): `plugin/HdmiCecSinkImplementation.h`, `plugin/HdmiCecSinkImplementation.cpp`
- CEC bus transport (libccec `Connection` carrying CEC frames to and from the bus): `plugin/HdmiCecSinkImplementation.cpp`

- The `HdmiCecSink` plugin (callsign `org.rdk.HdmiCecSink`) exposes JSON-RPC and forwards each call to the out-of-process implementation obtained through COM-RPC within 5 seconds; notifications travel back the same way and are published to JSON-RPC subscribers.
- The implementation depends on the DeviceSettings plugin (HDMI-In hot-plug, initialization trigger), the UserSettings plugin (presentation language) and the power manager (power state changes).
- CEC traffic is handled by a polling thread (device discovery), a key-forwarding queue and an ARC routing state machine with a 4 second start/stop timer.

## External Interfaces

- **Callsign:** `org.rdk.HdmiCecSink`, JSON-RPC over Thunder.
- **Methods (26):** `getActiveRoute`, `getActiveSource`, `getAudioDeviceConnectedStatus`, `getDeviceList`, `getEnabled`, `getOSDName`, `getVendorId`, `printDeviceList`, `requestActiveSource`, `requestAudioDevicePowerStatus`, `requestShortAudioDescriptor`, `sendAudioDevicePowerOnMessage`, `sendGetAudioStatusMessage`, `sendKeyPressEvent`, `sendStandbyMessage`, `sendUserControlPressed`, `sendUserControlReleased`, `setActivePath`, `setActiveSource`, `setEnabled`, `setLatencyInfo`, `setMenuLanguage`, `setOSDName`, `setRoutingChange`, `setVendorId`, `setupARCRouting`.
- **Notifications (20):** `arcInitiationEvent`, `arcTerminationEvent`, `onActiveSourceChange`, `onDeviceAdded`, `onDeviceInfoUpdated`, `onDeviceRemoved`, `onImageViewOnMsg`, `onInActiveSource`, `onKeyPressEvent`, `onKeyReleaseEvent`, `onTextViewOnMsg`, `onWakeupFromStandby`, `reportAudioDeviceConnectedStatus`, `reportAudioDevicePowerStatus`, `reportAudioStatusEvent`, `reportCecEnabledEvent`, `reportFeatureAbortEvent`, `setSystemAudioModeEvent`, `shortAudiodescriptorEvent`, `standbyMessageReceived`.
- **Persisted settings file:** `/opt/persistent/ds/cecData_2.json`.
- **Interface definition:** `IHdmiCecSink.h` (entservices-apis); human-readable reference in `HdmiCecSink.md`.

**Method parameters and results.** Every method returns an object. Methods marked "success only" return `{"success": <bool>}`; getters return the listed fields plus `success`.

| Method | Input parameters (type) | Result fields (type) |
|---|---|---|
| `getActiveRoute` | none | `available` (bool), `length` (uint8), `pathList` (array of logicalAddress, physicalAddress, deviceType, vendorID, osdName), `ActiveRoute` (string), `success` |
| `getActiveSource` | none | `available` (bool), `logicalAddress` (uint8), `physicalAddress`, `deviceType`, `cecVersion`, `osdName`, `vendorID`, `powerStatus`, `port` (strings), `success` |
| `getAudioDeviceConnectedStatus` | none | `connected` (bool), `success` |
| `getDeviceList` | none | `numberofdevices` (uint32), `deviceList` (array of logicalAddress, physicalAddress, deviceType, cecVersion, osdName, vendorID, powerStatus, portNumber), `success` |
| `getEnabled` | none | `enabled` (bool), `success` |
| `getOSDName` | none | `name` (string), `success` |
| `getVendorId` | none | `vendorid` (string), `success` |
| `printDeviceList` | none | `printed` (bool), `success` |
| `requestActiveSource`, `requestAudioDevicePowerStatus`, `requestShortAudioDescriptor`, `sendAudioDevicePowerOnMessage`, `sendGetAudioStatusMessage`, `sendStandbyMessage`, `setActiveSource` | none | success only |
| `sendKeyPressEvent`, `sendUserControlPressed` | `logicalAddress` (uint32), `keyCode` (uint32) | success only |
| `sendUserControlReleased` | `logicalAddress` (uint32) | success only |
| `setActivePath` | `activePath` (string, for example "1.0.0.0") | success only |
| `setEnabled`, `setupARCRouting` | `enabled` (bool) | success only |
| `setMenuLanguage` | `language` (string) | success only |
| `setOSDName` | `name` (string) | success only |
| `setVendorId` | `vendorid` (string, hexadecimal) | success only |
| `setRoutingChange` | `oldPort`, `newPort` (strings) | success only |
| `setLatencyInfo` | `videoLatency`, `lowLatencyMode`, `audioOutputCompensated`, `audioOutputDelay` (numeric strings) | success only |

Notification parameters: events carrying a device use `logicalAddress` (int), plus `physicalAddress` (string) for `onActiveSourceChange` and `onInActiveSource`, `keyCode` (int) for `onKeyPressEvent`, `muteStatus` and `volumeLevel` (int) for `reportAudioStatusEvent`, `opcode` and `FeatureAbortReason` (int) for `reportFeatureAbortEvent`, `powerStatus` (int) for `reportAudioDevicePowerStatus`, `status` (string) for the ARC events, `status` and `audioDeviceConnected` (strings) for `reportAudioDeviceConnectedStatus`, `cecEnable` (string) for `reportCecEnabledEvent`, `audioMode` (string) for `setSystemAudioModeEvent`, and `shortAudioDescriptor` (string) for `shortAudiodescriptorEvent`.

**Usage example** (from `HdmiCecSink.md`):

```
curl -H 'content-type:text/plain;' --data-binary '{"jsonrpc": "2.0", "id": 19, "method": "org.rdk.HdmiCecSink.setEnabled", "params": {"enabled": true}}' http://127.0.0.1:9998/jsonrpc

{"jsonrpc": "2.0", "id": 19, "result": {"success": true}}
```

## Performance

- Implementation creation timeout: 5 seconds.
- ARC start/stop completion timeout: 4 seconds, after which a "failure" event is sent.
- Power status refresh interval: roughly 60 seconds.
- Default latency values: video latency 100, flags 3, audio output delay 100.
- Validation: no dedicated performance tests or benchmarks exist, and no measured results are recorded; the timing values above are fixed constants of the implementation.

## Security

- **Trust boundary:** Access to the JSON-RPC methods is controlled by the Thunder framework. The plugin performs no authentication or authorization of its own.
- **Threats considered:** The HDMI-CEC bus has no authentication, so any connected device can send Standby, Set System Audio Mode, Feature Abort, key and routing messages that the plugin acts on or republishes as notifications.
- **Mitigations in place:** The plugin SHALL apply these controls, each also stated as a requirement above: unsupported key codes are dropped; `setLatencyInfo` rejects empty or non-numeric values with `ERROR_BAD_REQUEST`; `setRoutingChange` rejects port names that do not contain "HDMI" or "TV"; an unparsable vendor ID falls back to the default; the "on" system-audio-mode and audio power events are suppressed while the TV is not powered on.
- **Persisted data:** Settings in `/opt/persistent/ds/cecData_2.json` are loaded as read, with defaults only for missing keys; protection of that file relies on filesystem permissions.
- **Validation:** No security-specific tests or audits exist in this repository. A Coverity build script (`cov_build.sh`) provides static analysis, but its results are not tracked here.

## Versioning & Compatibility

- **Plugin API version:** Reported as major.minor.patch in the plugin metadata, currently 1.3.10 in `plugin/HdmiCecSink.cpp`. The interface `IHdmiCecSink` is versioned separately and is listed as 1.0.0 in `HdmiCecSink.md`.
- **Release versions:** Repository releases are tagged with semantic versions (for example 2.0.1, 2.0.0 and 1.4.8 in `CHANGELOG.md`).
- **CEC protocol version:** The TV reports CEC 1.4 by default. The RFC parameter `Device.DeviceInfo.X_RDKCENTRAL-COM_RFC.Feature.HdmiCecSink.CECVersion` can set it, and a value of 2.0 enables the CEC 2.0 behavior in the implementation.
- **Compatibility:** The lowerCamel method and notification names listed above are the client contract. No backward-compatibility guarantee or deprecation policy is documented; see Open Queries.
- **Migration:** Release 2.0.0 changed the plugin from direct device-settings access to the DeviceSettings plugin over COM-RPC, which is why initialization now waits for that plugin (see "Deferred start until DeviceSettings is ready").

## Conformance Testing & Validation

- Each `#### Scenario:` in the Requirements section is a candidate test case.
- Existing tests: `Tests/L1Tests/tests/test_HdmiCecSink.cpp` (L1, roughly 220 test cases) and `Tests/L2Tests/tests/HdmiCecSink_L2Test.cpp` (L2, roughly 100 test cases).
- How to run: the L1 and L2 suites run through the GitHub workflows `.github/workflows/L1-tests.yml` and `.github/workflows/L2-tests.yml`, triggered by `.github/workflows/tests-trigger.yml`. `Tests/README.md` describes running them locally with `act`.
- Results: pass/fail results are reported by those workflow runs on pushes and pull requests to main, develop, sprint and release branches. Coverage builds use `Tests/gcc-with-coverage.cmake`.
- `openspec validate --specs --strict` validates this spec's structure.

## Covered Code
- plugin/HdmiCecSink.cpp:
    - HdmiCecSink::Initialize
    - HdmiCecSink::Deinitialize
    - HdmiCecSink::Information
    - HdmiCecSink::Deactivated
- plugin/HdmiCecSink.h:
    - HdmiCecSink::Notification (all IHdmiCecSink::INotification handlers)
    - HdmiCecSink::Deactivated
- plugin/HdmiCecSinkImplementation.cpp:
    - HdmiCecSinkImplementation::Configure
    - HdmiCecSinkImplementation::Register
    - HdmiCecSinkImplementation::Unregister
    - HdmiCecSinkImplementation::InitializeAfterDSReady
    - HdmiCecSinkImplementation::OnDeviceSettingsActivated
    - HdmiCecSinkImplementation::OnDeviceSettingsDeactivated
    - HdmiCecSinkImplementation::loadSettings
    - HdmiCecSinkImplementation::SetEnabled
    - HdmiCecSinkImplementation::GetEnabled
    - HdmiCecSinkImplementation::setEnabled
    - HdmiCecSinkImplementation::CECEnable
    - HdmiCecSinkImplementation::CECDisable
    - HdmiCecSinkImplementation::GetActiveSource
    - HdmiCecSinkImplementation::GetActiveRoute
    - HdmiCecSinkImplementation::GetDeviceList
    - HdmiCecSinkImplementation::GetAudioDeviceConnectedStatus
    - HdmiCecSinkImplementation::SetOSDName
    - HdmiCecSinkImplementation::GetOSDName
    - HdmiCecSinkImplementation::SetVendorId
    - HdmiCecSinkImplementation::GetVendorId
    - HdmiCecSinkImplementation::PrintDeviceList
    - HdmiCecSinkImplementation::SetActiveSource
    - HdmiCecSinkImplementation::SetActivePath
    - HdmiCecSinkImplementation::RequestActiveSource
    - HdmiCecSinkImplementation::SetRoutingChange
    - HdmiCecSinkImplementation::SetMenuLanguage
    - HdmiCecSinkImplementation::SetupARCRouting
    - HdmiCecSinkImplementation::RequestShortAudioDescriptor
    - HdmiCecSinkImplementation::SendStandbyMessage
    - HdmiCecSinkImplementation::SendAudioDevicePowerOnMessage
    - HdmiCecSinkImplementation::SendKeyPressEvent
    - HdmiCecSinkImplementation::SendUserControlPressed
    - HdmiCecSinkImplementation::SendUserControlReleased
    - HdmiCecSinkImplementation::SendGetAudioStatusMessage
    - HdmiCecSinkImplementation::SetLatencyInfo
    - HdmiCecSinkImplementation::RequestAudioDevicePowerStatus
    - HdmiCecSinkImplementation::onPowerModeChanged
    - HdmiCecSinkImplementation::onPresentationLanguageChanged
    - HdmiCecSinkImplementation::onHdmiHotPlug
    - HdmiCecSinkImplementation::updateArcState
    - HdmiCecSinkImplementation::arcStartStopTimerFunction
    - HdmiCecSinkImplementation::startArc
    - HdmiCecSinkImplementation::stopArc
    - HdmiCecSinkImplementation::threadArcRouting
    - HdmiCecSinkImplementation::Process_InitiateArc
    - HdmiCecSinkImplementation::Process_TerminateArc
    - HdmiCecSinkImplementation::Process_SetSystemAudioMode_msg
    - HdmiCecSinkImplementation::Process_ReportAudioStatus_msg
    - HdmiCecSinkImplementation::Process_ShortAudioDescriptor_msg
    - HdmiCecSinkImplementation::reportAudioDevicePowerStatusInfo
    - HdmiCecSinkImplementation::updateImageViewOn
    - HdmiCecSinkImplementation::updateTextViewOn
    - HdmiCecSinkImplementation::updateActiveSource
    - HdmiCecSinkImplementation::updateInActiveSource
    - HdmiCecSinkImplementation::addDevice
    - HdmiCecSinkImplementation::removeDevice
    - HdmiCecSinkImplementation::threadRun
    - HdmiCecSinkImplementation::threadSendKeyEvent
    - HdmiCecSinkImplementation::getUIKeyCode
    - HdmiCecSinkImplementation::SendKeyPressMsgEvent
    - HdmiCecSinkImplementation::SendKeyReleaseMsgEvent
    - HdmiCecSinkImplementation::SendStandbyMsgEvent
    - HdmiCecSinkImplementation::reportFeatureAbortEvent
    - HdmiCecSinkImplementation::mapToIso639_2
    - HdmiCecSinkImplementation::setLatencyInfo
    - HdmiCecSinkImplementation::setStreamPath
    - HdmiCecSinkImplementation::setRoutingChange
    - HdmiCecSinkImplementation::printDeviceList
    - HdmiCecSinkImplementation::request
    - HdmiCecSinkImplementation::requestType
    - HdmiCecSinkImplementation::requestStatus
    - HdmiCecSinkFrameListener::notify
    - HdmiCecSinkProcessor::process (CEC message handlers)
- plugin/HdmiCecSinkImplementation.h:
    - HdmiCecSinkProcessor::process (CEC message handlers)
    - HdmiCecSinkFrameListener::notify
    - CECDeviceParams
    - isAllUpdated
    - update
    - acquire
    - try_lock
    - release
    - Create
    - Dispatch
    - dispatchEvent
    - registerEventHandlers
    - InitializePowerManager
    - InitializeAfterDSReady
    - ~HdmiCecSinkImplementation
    - loadSettings
    - getEnabled
    - setEnabled
    - CECEnable
    - CECDisable
    - allocateLAforTV
    - allocateLogicalAddress
    - getPhysicalAddress
    - getCecVersion
    - getAudioDeviceConnectedStatus
    - addDevice
    - removeDevice
    - pingDevices
    - request
    - requestType
    - requestStatus
    - threadRun
    - CheckHdmiInState
    - onHdmiHotPlug
    - onPowerModeChanged
    - onPresentationLanguageChanged
    - updateDeviceChain
    - updateActiveSource
    - updateInActiveSource
    - updateImageViewOn
    - updateTextViewOn
    - sendDeviceUpdateInfo
    - getActiveRoute
    - setActiveSource
    - requestActiveSource
    - setStreamPath
    - setRoutingChange
    - printDeviceList
    - mapToIso639_2
    - setCurrentLanguage
    - sendMenuLanguage
    - startArc
    - stopArc
    - requestArcInitiation
    - requestArcTermination
    - updateArcState
    - arcStartStopTimerFunction
    - threadArcRouting
    - Process_InitiateArc
    - Process_TerminateArc
    - Send_Request_Arc_Initiation_Message
    - Send_Report_Arc_Initiated_Message
    - Send_Request_Arc_Termination_Message
    - Send_Report_Arc_Terminated_Message
    - Process_SetSystemAudioMode_msg
    - Process_ReportAudioStatus_msg
    - Process_ShortAudioDescriptor_msg
    - Send_ShortAudioDescriptor_Event
    - requestShortaudioDescriptor
    - systemAudioModeRequest
    - sendGiveAudioStatusMsg
    - audioStatusTimerFunction
    - reportAudioDevicePowerStatusInfo
    - sendStandbyMessage
    - SendStandbyMsgEvent
    - sendFeatureAbort
    - reportFeatureAbortEvent
    - threadSendKeyEvent
    - getUIKeyCode
    - sendKeyPressEvent
    - sendKeyReleaseEvent
    - sendUserControlPressed
    - sendUserControlReleased
    - SendKeyPressMsgEvent
    - SendKeyReleaseMsgEvent
    - setLatencyInfo
    - updateCurrentLatency
    - persistSettings (declared only, no definition; settings are persisted by setEnabled, SetOSDName and SetVendorId)
    - persistOTPSettings (declared only, no definition)
    - persistOSDName (declared only, no definition; see SetOSDName)
    - persistVendorId (declared only, no definition; see SetVendorId)
    - cecMonitoringThread (declared only, no definition; device polling is done by threadRun)
    - getLogicalAddress (declared only, no definition; see allocateLogicalAddress)
    - cecAddressesChanged (declared only, no definition)
- plugin/HdmiCecSink.config:
    - callsign, preconditions, autostart, root configuration
- plugin/HdmiCecSink.conf.in:
    - callsign, preconditions, autostart, root configuration
- Tests/L1Tests/tests/test_HdmiCecSink.cpp:
    - HdmiCecSink L1 tests
- Tests/L2Tests/tests/HdmiCecSink_L2Test.cpp:
    - HdmiCecSink L2 tests

---

## Open Queries
- `plugin/HdmiCecSink.config` reads `PLUGIN_HDMICECSOURCE_MODE` while `plugin/HdmiCecSink.conf.in` reads `PLUGIN_HDMICECSINK_MODE`; which is intended?
- Plugin API version is 1.3.10 in `HdmiCecSink.cpp` but 1.3.7 in `HdmiCecSinkImplementation.cpp`, and `HdmiCecSink.md` lists the interface as 1.0.0; which version is authoritative?
- `IHdmiCecSink.h` is not in this repository (it comes from entservices-apis); how should its version be tracked against this spec?
- `IHdmiCecSink.h` examples for `getDeviceList` show a `port` field, but the returned field is `portNumber`; which is intended?
- Deactivation persists `cecEnabled` as false, so a restart leaves CEC disabled until `setEnabled` is called again; is this intended?
- The persisted `cecOTPEnabled` setting is loaded but no method in the interface reads or changes it; what is its intended behavior?
- No coverage mapping was verified for the L1/L2 tests; which scenarios do they exercise?
- `HdmiCecSinkImplementation.h` declares `cecMonitoringThread`, `persistSettings`, `persistOTPSettings`, `persistOSDName`, `persistVendorId`, `getLogicalAddress` and `cecAddressesChanged`, but none is defined or used in the code; should they be removed? They are listed under Covered Code only so they are traceable until that is decided.
- The plugin has no authentication or authorization of its own; is Thunder-level access control sufficient, and should security requirements be added?
- No backward-compatibility guarantee or deprecation policy is documented for the JSON-RPC methods and notifications; should one be defined?
- No performance or security tests exist; should any be added, and with what targets?

## References
- [HdmiCecSink.md](../../../HdmiCecSink.md)
- [IHdmiCecSink.h](https://github.com/rdkcentral/entservices-apis/tree/main/apis/HdmiCecSink/IHdmiCecSink.h)
- [plugin/README.md](../../../plugin/README.md)
- [CHANGELOG.md](../../../CHANGELOG.md)
- [Change baseline-hdmicecsink-spec proposal](../../changes/archive/2026-12-22-baseline-hdmicecsink-spec/proposal.md)

## Change History
- [2026-12-22] - openspec-sync-specs - Created from change baseline-hdmicecsink-spec.
- [2026-12-22] - openspec-templater - Restructured to match spec template.
- [2026-12-22] - openspec-coverage follow-up - Added header methods to Covered Code and an architecture diagram.
- [2026-12-22] - openspec-coverage follow-up - Filled Security, Versioning, Performance validation, Conformance and External Interfaces detail; mapped declared-only methods.
