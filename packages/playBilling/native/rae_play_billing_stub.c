/* playBilling where there is no Google Play (the Mac, iOS, Linux): nothing starts
 * (docs/play-billing.md). */
#include "rae_play_billing.h"

int64_t rae_play_billing_available(void) { return 0; }
int64_t rae_play_billing_connect(void) { return 0; }
int64_t rae_play_billing_products(const uint8_t* ids, int64_t length, int64_t subscriptions) {
  (void)ids; (void)length; (void)subscriptions;
  return 0;
}
int64_t rae_play_billing_purchase(const uint8_t* productId, int64_t length, const uint8_t* offerToken,
                                  int64_t tokenLength) {
  (void)productId; (void)length; (void)offerToken; (void)tokenLength;
  return 0;
}
int64_t rae_play_billing_purchases(int64_t subscriptions) { (void)subscriptions; return 0; }
int64_t rae_play_billing_acknowledge(const uint8_t* token, int64_t length) { (void)token; (void)length; return 0; }
int64_t rae_play_billing_consume(const uint8_t* token, int64_t length) { (void)token; (void)length; return 0; }
int64_t rae_play_billing_poll(int64_t request) { (void)request; return -1; }
int64_t rae_play_billing_result_length(int64_t request) { (void)request; return 0; }
void rae_play_billing_result_copy(int64_t request, uint8_t* into) { (void)request; (void)into; }
void rae_play_billing_release(int64_t request) { (void)request; }
int64_t rae_play_billing_update_length(void) { return 0; }
void rae_play_billing_update_take(uint8_t* into) { (void)into; }
