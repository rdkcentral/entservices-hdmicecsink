# Spec Delta

## Purpose

Defines the behavior of the `org.rdk.HdmiCecSink` Thunder plugin, which lets a TV (HDMI-CEC sink) discover and control connected CEC devices, route audio over ARC, and report CEC events to JSON-RPC clients.

## ADDED Requirements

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
