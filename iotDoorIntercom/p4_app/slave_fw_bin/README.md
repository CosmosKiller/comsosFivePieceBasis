# C6 Hosted slave image (staged for P4→C6 SDIO OTA)

Place Espressif `network_adapter.bin` here (copied by `scripts/build_c6.sh`):

```text
slave_fw_bin/network_adapter.bin
```

On `idf.py flash` of `p4_app`, this binary is written to the host `slave_fw` partition.
At boot, if the running C6 Hosted version differs, P4 pushes it over SDIO via
`esp_hosted_slave_ota_*` — **no Prog-C6 cable**.

First-time / bricked C6 still needs Prog-C6 + `idf.py -C network_adapter flash`.
