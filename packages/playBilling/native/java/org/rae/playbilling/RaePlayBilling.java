// The playBilling package's Java (docs/play-billing.md): Google Play Billing Library 8 for a Rae app.
// Billing's calls are asynchronous, so each one is a REQUEST: it starts here and returns its id,
// its callback stores a JSON result, and the C glue (rae_play_billing_android.c) polls it and
// copies the result. Purchases Play reports later (onPurchasesUpdated) wait in a queue as JSON.
// No policy lives here: what to sell, what a purchase unlocks, the server's check of the
// purchase token, and when to acknowledge or consume are the app's.
//
// Platform reason: the Play Billing Library is Java only (an AAR with its own dependencies,
// packages/playBilling/native/android/maven.lock).
package org.rae.playbilling;

import android.app.Activity;
import android.content.Context;
import com.android.billingclient.api.AcknowledgePurchaseParams;
import com.android.billingclient.api.BillingClient;
import com.android.billingclient.api.BillingClientStateListener;
import com.android.billingclient.api.BillingFlowParams;
import com.android.billingclient.api.BillingResult;
import com.android.billingclient.api.ConsumeParams;
import com.android.billingclient.api.PendingPurchasesParams;
import com.android.billingclient.api.ProductDetails;
import com.android.billingclient.api.Purchase;
import com.android.billingclient.api.QueryProductDetailsParams;
import com.android.billingclient.api.QueryPurchasesParams;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicLong;
import org.json.JSONArray;
import org.json.JSONObject;

public final class RaePlayBilling {
  private static BillingClient client;
  private static final AtomicLong nextRequest = new AtomicLong(1);
  // a request's JSON once its callback came (absent while it runs)
  private static final Map<Long, String> results = new ConcurrentHashMap<>();
  private static final Map<Long, Boolean> running = new ConcurrentHashMap<>();
  // product details by id from the last product request, for launching a purchase
  private static final Map<String, ProductDetails> known = new ConcurrentHashMap<>();
  private static final ConcurrentLinkedQueue<String> updates = new ConcurrentLinkedQueue<>();

  private RaePlayBilling() {}

  private static long begin() {
    long id = nextRequest.getAndIncrement();
    running.put(id, Boolean.TRUE);
    return id;
  }

  private static void finish(long id, JSONObject result) {
    results.put(id, result.toString());
    running.remove(id);
  }

  private static JSONObject outcome(BillingResult result) {
    JSONObject json = new JSONObject();
    try {
      json.put("responseCode", result.getResponseCode());
      json.put("debugMessage", result.getDebugMessage() == null ? "" : result.getDebugMessage());
    } catch (Exception ignored) {
    }
    return json;
  }

  private static JSONObject failure(int code, String message) {
    JSONObject json = new JSONObject();
    try {
      json.put("responseCode", code);
      json.put("debugMessage", message);
    } catch (Exception ignored) {
    }
    return json;
  }

  static JSONObject purchaseJson(Purchase purchase) throws Exception {
    JSONObject json = new JSONObject();
    json.put("orderId", purchase.getOrderId() == null ? "" : purchase.getOrderId());
    JSONArray products = new JSONArray();
    for (String product : purchase.getProducts()) products.put(product);
    json.put("products", products);
    json.put("purchaseToken", purchase.getPurchaseToken());
    json.put("purchaseState", purchase.getPurchaseState());
    json.put("acknowledged", purchase.isAcknowledged());
    json.put("autoRenewing", purchase.isAutoRenewing());
    json.put("purchaseTimeMs", purchase.getPurchaseTime());
    json.put("quantity", purchase.getQuantity());
    return json;
  }

  static JSONArray purchasesJson(List<Purchase> purchases) throws Exception {
    JSONArray array = new JSONArray();
    if (purchases != null) for (Purchase purchase : purchases) array.put(purchaseJson(purchase));
    return array;
  }

  // Connect to Play (once; a later call reports the same state): a request whose result is the
  // connection's response code (0 OK; 3 BILLING_UNAVAILABLE where Play is missing or too old)
  public static long connect(Context context) {
    long id = begin();
    try {
      if (client == null) {
        client = BillingClient.newBuilder(context.getApplicationContext())
            .setListener((result, purchases) -> {
              try {
                JSONObject update = outcome(result);
                update.put("purchases", purchasesJson(purchases));
                updates.add(update.toString());
              } catch (Exception ignored) {
              }
            })
            .enablePendingPurchases(PendingPurchasesParams.newBuilder().enableOneTimeProducts().build())
            .enableAutoServiceReconnection()
            .build();
      }
      if (client.isReady()) {
        finish(id, failure(BillingClient.BillingResponseCode.OK, ""));
        return id;
      }
      client.startConnection(new BillingClientStateListener() {
        @Override
        public void onBillingSetupFinished(BillingResult result) {
          finish(id, outcome(result));
        }

        @Override
        public void onBillingServiceDisconnected() {
          if (running.containsKey(id)) {
            finish(id, failure(BillingClient.BillingResponseCode.SERVICE_DISCONNECTED, "disconnected"));
          }
        }
      });
    } catch (Throwable error) {
      finish(id, failure(BillingClient.BillingResponseCode.DEVELOPER_ERROR, String.valueOf(error)));
    }
    return id;
  }

  private static boolean notReady(long id) {
    if (client != null && client.isReady()) return false;
    finish(id, failure(BillingClient.BillingResponseCode.SERVICE_DISCONNECTED, "not connected: connect first"));
    return true;
  }

  // Product details for ids separated by '\n'; `subscriptions` 1 for subscription ids, 0 for
  // one-time products
  public static long products(byte[] ids, int subscriptions) {
    long id = begin();
    if (notReady(id)) return id;
    String type = subscriptions != 0 ? BillingClient.ProductType.SUBS : BillingClient.ProductType.INAPP;
    List<QueryProductDetailsParams.Product> list = new ArrayList<>();
    for (String product : new String(ids, StandardCharsets.UTF_8).split("\n")) {
      if (product.isEmpty()) continue;
      list.add(QueryProductDetailsParams.Product.newBuilder().setProductId(product).setProductType(type).build());
    }
    if (list.isEmpty()) {
      finish(id, failure(BillingClient.BillingResponseCode.DEVELOPER_ERROR, "no product ids"));
      return id;
    }
    client.queryProductDetailsAsync(QueryProductDetailsParams.newBuilder().setProductList(list).build(),
        (result, details) -> {
          JSONObject json = outcome(result);
          try {
            JSONArray products = new JSONArray();
            for (ProductDetails product : details.getProductDetailsList()) {
              known.put(product.getProductId(), product);
              JSONObject item = new JSONObject();
              item.put("id", product.getProductId());
              item.put("productType", product.getProductType());
              item.put("name", product.getName());
              item.put("title", product.getTitle());
              item.put("description", product.getDescription());
              ProductDetails.OneTimePurchaseOfferDetails oneTime = product.getOneTimePurchaseOfferDetails();
              JSONArray offers = new JSONArray();
              // every key always there (Rae's fromJson reads them all): a subscription's price is
              // its offers'
              item.put("price", "");
              item.put("priceMicros", 0);
              item.put("currency", "");
              if (oneTime != null) {
                item.put("price", oneTime.getFormattedPrice());
                item.put("priceMicros", oneTime.getPriceAmountMicros());
                item.put("currency", oneTime.getPriceCurrencyCode());
              }
              if (product.getSubscriptionOfferDetails() != null) {
                for (ProductDetails.SubscriptionOfferDetails offer : product.getSubscriptionOfferDetails()) {
                  JSONObject offerJson = new JSONObject();
                  offerJson.put("offerToken", offer.getOfferToken());
                  offerJson.put("basePlanId", offer.getBasePlanId());
                  offerJson.put("offerId", offer.getOfferId() == null ? "" : offer.getOfferId());
                  offerJson.put("price", "");
                  offerJson.put("priceMicros", 0);
                  offerJson.put("currency", "");
                  offerJson.put("billingPeriod", "");
                  List<ProductDetails.PricingPhase> phases = offer.getPricingPhases().getPricingPhaseList();
                  if (!phases.isEmpty()) {
                    ProductDetails.PricingPhase phase = phases.get(phases.size() - 1);
                    offerJson.put("price", phase.getFormattedPrice());
                    offerJson.put("priceMicros", phase.getPriceAmountMicros());
                    offerJson.put("currency", phase.getPriceCurrencyCode());
                    offerJson.put("billingPeriod", phase.getBillingPeriod());
                  }
                  offers.put(offerJson);
                }
              }
              item.put("offers", offers);
              products.put(item);
            }
            json.put("products", products);
            JSONArray unfetched = new JSONArray();
            for (com.android.billingclient.api.UnfetchedProduct missing : details.getUnfetchedProductList()) {
              unfetched.put(missing.getProductId());
            }
            json.put("unfetched", unfetched);
          } catch (Exception error) {
            json = failure(BillingClient.BillingResponseCode.ERROR, String.valueOf(error));
          }
          finish(id, json);
        });
    return id;
  }

  // Show Play's purchase sheet for a product a products request found (`offerToken` a subscription
  // offer's, or empty). The result is whether the sheet opened; the purchase comes as an update.
  public static long purchase(Activity activity, byte[] productId, byte[] offerToken) {
    long id = begin();
    if (notReady(id)) return id;
    ProductDetails details = known.get(new String(productId, StandardCharsets.UTF_8));
    if (details == null) {
      finish(id, failure(BillingClient.BillingResponseCode.DEVELOPER_ERROR, "unknown product: request its details first"));
      return id;
    }
    String token = new String(offerToken, StandardCharsets.UTF_8);
    activity.runOnUiThread(() -> {
      try {
        BillingFlowParams.ProductDetailsParams.Builder product =
            BillingFlowParams.ProductDetailsParams.newBuilder().setProductDetails(details);
        if (!token.isEmpty()) product.setOfferToken(token);
        List<BillingFlowParams.ProductDetailsParams> list = new ArrayList<>();
        list.add(product.build());
        BillingResult result = client.launchBillingFlow(activity,
            BillingFlowParams.newBuilder().setProductDetailsParamsList(list).build());
        finish(id, outcome(result));
      } catch (Throwable error) {
        finish(id, failure(BillingClient.BillingResponseCode.DEVELOPER_ERROR, String.valueOf(error)));
      }
    });
    return id;
  }

  // The purchases Play holds for this user (owned, and unconsumed one-time products): what an app
  // checks at start to finish what an earlier run did not
  public static long purchases(int subscriptions) {
    long id = begin();
    if (notReady(id)) return id;
    String type = subscriptions != 0 ? BillingClient.ProductType.SUBS : BillingClient.ProductType.INAPP;
    client.queryPurchasesAsync(QueryPurchasesParams.newBuilder().setProductType(type).build(), (result, list) -> {
      JSONObject json = outcome(result);
      try {
        json.put("purchases", purchasesJson(list));
      } catch (Exception error) {
        json = failure(BillingClient.BillingResponseCode.ERROR, String.valueOf(error));
      }
      finish(id, json);
    });
    return id;
  }

  // Acknowledge a purchase (a subscription or a one-time product kept): Play refunds one not
  // acknowledged within three days
  public static long acknowledge(byte[] purchaseToken) {
    long id = begin();
    if (notReady(id)) return id;
    client.acknowledgePurchase(AcknowledgePurchaseParams.newBuilder()
        .setPurchaseToken(new String(purchaseToken, StandardCharsets.UTF_8)).build(),
        result -> finish(id, outcome(result)));
    return id;
  }

  // Consume a one-time product (a consumable: gems), which also acknowledges it and lets it be
  // bought again
  public static long consume(byte[] purchaseToken) {
    long id = begin();
    if (notReady(id)) return id;
    client.consumeAsync(ConsumeParams.newBuilder()
        .setPurchaseToken(new String(purchaseToken, StandardCharsets.UTF_8)).build(),
        (result, token) -> finish(id, outcome(result)));
    return id;
  }

  // 0 running, 1 done, -1 no such request
  public static int poll(long id) {
    if (results.containsKey(id)) return 1;
    return running.containsKey(id) ? 0 : -1;
  }

  public static byte[] result(long id) {
    String json = results.get(id);
    return json == null ? new byte[0] : json.getBytes(StandardCharsets.UTF_8);
  }

  public static void release(long id) {
    results.remove(id);
    running.remove(id);
  }

  // The oldest purchases update not yet taken (its JSON), or an empty array for none
  public static byte[] takeUpdate() {
    String update = updates.poll();
    return update == null ? new byte[0] : update.getBytes(StandardCharsets.UTF_8);
  }
}
