# DEPRECATED — Amazon KVS product path (SKU5)

**Do not use for new builds.** CosmOS SKU5 dual-image firmware lives in:

- `iotDoorIntercom/c6_app/`
- `iotDoorIntercom/p4_app/`
- `iotDoorIntercom/components/cosmos_hosted_bridge/`

This directory kept historical patches that used to apply onto
`$KVS_SDK_PATH` (`esp-port-for-amazon-kvs-sdk`) for `streaming_only`.
Superseded by ADR-016 (CosmOS RTSP + Matter security I/O only).
