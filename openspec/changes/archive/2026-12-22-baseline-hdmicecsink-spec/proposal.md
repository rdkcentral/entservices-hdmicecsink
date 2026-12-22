# Proposal

## Why

The HdmiCecSink plugin has no OpenSpec specification. Its behavior is spread across `IHdmiCecSink.h` (maintained in the entservices-apis repository), `HdmiCecSink.md`, and the implementation. A baseline spec gives future changes a single contract to modify.

## What Changes

- Add one capability spec describing the externally observable behavior of the `org.rdk.HdmiCecSink` plugin as it exists today: activation, persisted settings, all 26 JSON-RPC methods, all 20 notifications, ARC routing, key forwarding, and power/hot-plug reactions.
- No code, API, or configuration changes.
- Known gaps found while reading the code (not requirements) are recorded in the spec's notes, not fixed here.

## Known Gaps (observed, not requirements)

- `plugin/HdmiCecSink.config` reads `PLUGIN_HDMICECSOURCE_MODE`; `HdmiCecSink.conf.in` reads `PLUGIN_HDMICECSINK_MODE`.
- Plugin API version is 1.3.10 in the plugin and 1.3.7 in the implementation; `HdmiCecSink.md` lists the interface as 1.0.0.
- `IHdmiCecSink.h` is not in this repository; it comes from entservices-apis.
- `IHdmiCecSink.h` examples for `getDeviceList` show a `port` field, but the returned field is `portNumber`.
- Deactivation persists `cecEnabled` as false, so a restart leaves CEC disabled until `setEnabled` is called again.

## Capabilities

### New Capabilities
- `entservice-hdmicecsink`: HDMI-CEC sink (TV) control plugin exposed over Thunder JSON-RPC as `org.rdk.HdmiCecSink`.

### Modified Capabilities

## Impact

- Adds `openspec/specs/entservice-hdmicecsink/spec.md` once synced.
- No impact on `plugin/`, build files, or tests.
