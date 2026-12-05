# packages/playBilling — Google Play Billing

Selling in Google Play from a Rae app on Android, through Google's Play Billing Library 8.0.0: a
package (not the stdlib), `packages/playBilling`, which an app that sells declares. What a product
unlocks, the subscription rules, the server's check of a purchase token, and when to acknowledge or
consume are the app's. Its iOS counterpart is packages/storeKit (docs/store-kit.md); the two have
the same shape.

```rae
open playBilling/PlayBilling

let connect: PlayRequest = requestPlayConnect()                  # once, at start
let status: PlayRequestStatus = waitForPlayRequest(request: connect, timeoutMs: 20000)
let connection: PlayResult = playResult(request: connect)        # playOk when connected
releasePlayRequest(request: connect)

let request: PlayRequest = requestPlayProducts(ids: List(String) { "gems_100", "gems_500" })
# ... poll it each frame (playRequestStatus), then:
let products: List(PlayProduct) = products,
  let unknown: List(String) = unfetched,
  let result: PlayResult = result = playProductsResult(request: request)

let sheet: PlayRequest = requestPlayPurchase(productId: "gems_100")   # Play's purchase sheet
# each frame:
if let update: PlayPurchasesUpdate = nextPlayUpdate() { ... update.purchases ... }
```

## The API (PlayBilling.rae)

Billing's calls are asynchronous, so each is a `PlayRequest`: start it, poll it each frame
(`playRequestStatus`, or `waitForPlayRequest` off the frame loop), read its result, release it.

| request | result |
|---|---|
| `requestPlayConnect()` | `playResult`: `playOk` when connected (the library reconnects on its own after that) |
| `requestPlayProducts(ids:, subscriptions: false)` | `playProductsResult`: `PlayProduct`s (id, productType "inapp"/"subs", name, title, description, a one-time product's `price` text, `priceMicros`, `currency`; a subscription's `offers` with their `offerToken`, base plan and price) and the ids Play does not know |
| `requestPlayPurchase(productId:, offerToken: "")` | `playResult`: whether Play's sheet opened (`playUserCanceled`...); the purchase comes as an update |
| `requestPlayPurchases(subscriptions: false)` | `playPurchasesResult`: the purchases Play holds (owned subscriptions, unconsumed one-time products) |
| `requestPlayAcknowledge(purchaseToken:)` | `playResult` |
| `requestPlayConsume(purchaseToken:)` | `playResult` |

`nextPlayUpdate()` gives the purchases updates Play sent (after a purchase sheet, a pending purchase
paid later, a purchase made outside the app): a `PlayPurchasesUpdate` with Play's code and the
`PlayPurchase`s (orderId, products, `purchaseToken`, `purchaseState` one of `playStatePurchased`,
`playStatePending`, `playStateUnspecified`, acknowledged, autoRenewing, purchaseTimeMs, quantity).
`playBillingAvailable()` is true on Android; elsewhere every request answers id 0 and nothing starts.

## A consumable (gems), end to end

1. At start: connect; `requestPlayPurchases()` and finish every purchased one an earlier run left
   (step 4): a purchase is not lost when the app dies between paying and crediting.
2. Load the products, show their `price` (Play's localized text).
3. `requestPlayPurchase(productId:)`; poll `nextPlayUpdate()`. `playUserCanceled` is a cancel; a
   `playStatePending` purchase is paid later (cash at a shop): credit nothing yet, it comes again.
4. For a `playStatePurchased` one: send its `purchaseToken` (and product) to the app's server, which
   checks it with Google (the Play Developer API) and credits the gems once per token; then
   `requestPlayConsume(purchaseToken:)`. Play refunds a purchase neither consumed nor acknowledged
   within three days.

A subscription or a kept one-time product is acknowledged (`requestPlayAcknowledge`) instead of
consumed.

## How it is built

- `native/java/org/rae/playbilling/RaePlayBilling.java` calls the Billing Library: the requests, their
  JSON results, the purchases-updated queue (the client is made with pending purchases for one-time
  products and the library's automatic reconnection). A purchase sheet is launched on the
  activity's UI thread.
- `native/rae_play_billing_android.c`: one JNI call into it per C function (the platform reason: the
  Billing Library is Java only); `native/rae_play_billing_stub.c` elsewhere (iOS, the Mac).
- `native/android/maven.lock`: Billing 8.0.0 and its 43 dependencies, pinned with their sha256
  (docs/android-maven.md). gen-android.sh downloads and checks them, merges their manifests (the
  `com.android.vending.BILLING` permission, the proxy billing activities) and builds them into the
  app, without Gradle.

## Checks

`checks/playBilling` (an app that declares the package). On an emulator with no account, it checks
what needs none (2026-12-05, the API 35 `google_apis` image): the app builds with the library, the
Billing service answers the connection, and the image's stub Play Store (com.android.vending 1.8)
then drops the service before every request (the library's own reconnection answers 3, billing
unavailable), which the check reports as billing unavailable here and passes.

The purchase check needs Play itself and cannot run without these, set up once by a person:

1. **A Play Console app with products.** The check runs as an app already in Play (game proto4's own
   application id, whose one-time gem products exist), so build it with that package name:
   `RAE_ANDROID_PACKAGE=<the app's id>`. Its products must be active in the Play Console.
2. **A test track with a build.** An AAB of that app uploaded to the internal testing track
   (`RAE_ANDROID_BUNDLE=1`, signed with the upload key: tools/android/README.md "A release for Google
   Play"), the tester's Google account in the track's testers, and the tester opted in through the
   track's link.
3. **A licence tester.** Play Console, Settings, License testing: the same Google account. Its
   purchases use test cards and are never charged.
4. **A device with the real Play Store, signed in with that account**: a phone (the Redmi), or an
   emulator from a `google_apis_playstore` image (`sdkmanager
   "system-images;android-35;google_apis_playstore;arm64-v8a"`, a new AVD, the Play Store signed in;
   this machine has only `google_apis` images now).
5. **Run it**: build `checks/playBilling` with that package name and a `RAE_ANDROID_BUILD` (versionCode)
   no higher than the uploaded build's, install it on that device, and start it with
   `am start -n <package>/org.rae.app.RaeActivity --es raeEnv "'RAE_PLAY_PRODUCTS=<ids> RAE_PLAY_BUY=<one id>'"`;
   buy with a test card on Play's sheet. Its log (`adb logcat -s rae`) says the products with their
   prices, the purchases held, the update with the purchase's token, and the consume's answer.
