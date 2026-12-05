/* rae_play_billing.h — the C face of the playBilling package's Java (RaePlayBilling.java) over
 * Google Play Billing Library 8 (docs/play-billing.md). Billing's calls are asynchronous, so each
 * one is a REQUEST: it starts and returns its id (> 0; 0 when it could not start), the caller polls
 * it, then copies its result (UTF-8 JSON in the shape of the package's Rae types) and releases it.
 * Purchases Play reports later wait as updates. No policy lives here: what to sell, what a purchase
 * unlocks, the server's check of the purchase token and when to acknowledge or consume are the
 * app's. Off Android (rae_play_billing_stub.c) nothing starts and rae_play_billing_available is 0. */
#ifndef RAE_PLAY_BILLING_H
#define RAE_PLAY_BILLING_H
#include <stdint.h>

/* 1 on Android (whether Play is there is the connect request's answer), else 0 */
int64_t rae_play_billing_available(void);

/* Connect to Play: its result's responseCode is 0 when connected */
int64_t rae_play_billing_connect(void);
/* Product details: `ids` separated by '\n' (`length` bytes, no NUL); `subscriptions` 1 for
 * subscription ids, 0 for one-time products */
int64_t rae_play_billing_products(const uint8_t* ids, int64_t length, int64_t subscriptions);
/* Play's purchase sheet for a product a products request found; `offerToken` a subscription
 * offer's (length 0 for a one-time product). The purchase itself comes as an update. */
int64_t rae_play_billing_purchase(const uint8_t* productId, int64_t length, const uint8_t* offerToken,
                                  int64_t tokenLength);
/* The purchases Play holds for this user (subscriptions 1, or one-time products 0) */
int64_t rae_play_billing_purchases(int64_t subscriptions);
/* Acknowledge, or consume (a consumable), a purchase by its token */
int64_t rae_play_billing_acknowledge(const uint8_t* token, int64_t length);
int64_t rae_play_billing_consume(const uint8_t* token, int64_t length);

/* 0 running, 1 done, -1 no such request */
int64_t rae_play_billing_poll(int64_t request);
/* a done request's JSON: its length in bytes, then a copy of it into `into` */
int64_t rae_play_billing_result_length(int64_t request);
void rae_play_billing_result_copy(int64_t request, uint8_t* into);
/* forget a request and its result */
void rae_play_billing_release(int64_t request);

/* The oldest purchases update not yet taken: its JSON length (0: none), then take it */
int64_t rae_play_billing_update_length(void);
void rae_play_billing_update_take(uint8_t* into);

#endif
