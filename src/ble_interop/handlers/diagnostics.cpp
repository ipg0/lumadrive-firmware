#include "../ble_interop.hpp"
#include "diagnostics/diagnostics.hpp"

int ble_interop::handle_diagnostic_request(uint16_t connection, uint16_t, ble_gatt_access_ctxt* ctx,
                                           void*) {
  if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
    return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
  uint8_t bytes[20];
  const auto size = OS_MBUF_PKTLEN(ctx->om);
  if (!size || size > sizeof(bytes) || os_mbuf_copydata(ctx->om, 0, size, bytes))
    return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
  return diagnostics::submit(connection, bytes, size) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}
int ble_interop::handle_diagnostic_response(uint16_t connection, uint16_t,
                                            ble_gatt_access_ctxt* ctx, void*) {
  if (ctx->op != BLE_GATT_ACCESS_OP_READ_CHR)
    return BLE_ATT_ERR_READ_NOT_PERMITTED;
  uint8_t bytes[250];
  const auto size = diagnostics::response(connection, bytes, sizeof(bytes));
  return os_mbuf_append(ctx->om, bytes, size) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
}
