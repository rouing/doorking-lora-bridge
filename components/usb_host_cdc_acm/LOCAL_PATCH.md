# Local Patch: `espressif/usb_host_cdc_acm` 2.4.1

Vendored from `espressif/usb_host_cdc_acm` 2.4.1 (`eb0f02163be96dfc753cf43d1207329e44f1ca60`, omitting `host_test/`, `test_app/`, `.component_hash`, and `CHECKSUMS.json`) solely to add EP0 completion tracking (`ctrl_pending`) so a timed-out control transfer cannot have its buffer overwritten or its late completion consumed by a subsequent request.

## Changes

- `include/esp_private/cdc_host_common.h`: add `bool ctrl_pending;` next to `SemaphoreHandle_t ctrl_mux;` in `struct cdc_dev_s` (`calloc`-initialized to `false`).
- `cdc_acm_host.c`:
  - add `cdc_acm_ctrl_acquire()` which takes `ctrl_mux` and, when `ctrl_pending` is true, does a zero-wait take on `ctrl_transfer->context`, returning `ESP_ERR_NOT_FINISHED` without touching `ctrl_transfer` if the previous transfer has not completed (or clearing `ctrl_pending` once drained).
  - use `cdc_acm_ctrl_acquire()` and set `ctrl_pending = true` on completion timeout in both `cdc_acm_host_send_custom_request()` and `cdc_acm_host_enable_remote_wakeup()`.

Drop this local override and restore the registry dependency once upstream accepts the fix.
