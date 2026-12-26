// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.core

import android.app.Activity
import android.content.Context
import android.util.Log
import androidx.annotation.StringRes
import com.android.billingclient.api.AcknowledgePurchaseParams
import com.android.billingclient.api.BillingClient
import com.android.billingclient.api.BillingClientStateListener
import com.android.billingclient.api.BillingFlowParams
import com.android.billingclient.api.BillingResult
import com.android.billingclient.api.PendingPurchasesParams
import com.android.billingclient.api.ProductDetails
import com.android.billingclient.api.Purchase
import com.android.billingclient.api.PurchasesUpdatedListener
import com.android.billingclient.api.QueryProductDetailsParams
import com.android.billingclient.api.QueryPurchasesParams
import com.sbro.emucorer.BuildConfig
import com.sbro.emucorer.R
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.ui.theme.ThemeMode
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.launch

private const val TAG = "ProPurchaseManager"

enum class ProPurchaseTier(val productId: String) {
    BASE("emucorer_pro"),
    SUPPORTER("emucorer_pro_supporter"),
    PATRON("emucorer_pro_patron");

    companion object {
        val productIds: Set<String> = entries.mapTo(linkedSetOf(), ProPurchaseTier::productId)
    }
}

data class ProProductOffer(
    val tier: ProPurchaseTier,
    val title: String,
    val formattedPrice: String
)

fun availableProSupportOffers(
    offers: List<ProProductOffer>,
    ownedProductIds: Set<String>
): List<ProProductOffer> {
    val ownsSupportTier = ProPurchaseTier.SUPPORTER.productId in ownedProductIds ||
        ProPurchaseTier.PATRON.productId in ownedProductIds
    if (ownsSupportTier) return emptyList()
    return offers.filter { offer ->
        offer.tier != ProPurchaseTier.BASE && offer.tier.productId !in ownedProductIds
    }
}

fun canPurchaseProTier(
    tier: ProPurchaseTier,
    isProUnlocked: Boolean,
    ownedProductIds: Set<String>
): Boolean {
    if (tier.productId in ownedProductIds) return false
    val ownsSupportTier = ProPurchaseTier.SUPPORTER.productId in ownedProductIds ||
        ProPurchaseTier.PATRON.productId in ownedProductIds
    if (ownsSupportTier) return false
    return tier != ProPurchaseTier.BASE || !isProUnlocked
}

data class ProPurchaseState(
    val isProUnlocked: Boolean = false,
    val isPurchaseStatusVerified: Boolean = false,
    val isPurchaseInProgress: Boolean = false,
    val isProductLoading: Boolean = false,
    val isProductAvailable: Boolean = false,
    val productPrice: String? = null,
    val products: List<ProProductOffer> = emptyList(),
    val ownedProductIds: Set<String> = emptySet(),
    @param:StringRes val messageResId: Int? = null
)

class ProPurchaseManager private constructor(context: Context) : PurchasesUpdatedListener {

    private val appContext = context.applicationContext
    private val preferences = AppPreferences(appContext)
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private var productDetailsById: Map<String, ProductDetails> = emptyMap()

    // Source/tier of the billing flow started by purchase(); analytics only. Restores and
    // startup queries never set it, so they never log a purchase result.
    private val pendingLock = Any()
    private var pendingSource: String? = null
    @Volatile private var awaitsPayment = false
    private var pendingTier: ProPurchaseTier? = null

    private val billingClient = BillingClient.newBuilder(appContext)
        .setListener(this)
        .enablePendingPurchases(
            PendingPurchasesParams.newBuilder()
                .enableOneTimeProducts()
                .build()
        )
        .enableAutoServiceReconnection()
        .build()

    private val _state = MutableStateFlow(ProPurchaseState())
    val state: StateFlow<ProPurchaseState> = _state.asStateFlow()

    init {
        scope.launch {
            preferences.proUnlocked.distinctUntilChanged().collect { unlocked ->
                _state.value = _state.value.copy(isProUnlocked = unlocked)
            }
        }
        connect()
    }

    fun connect() {
        if (billingClient.isReady) {
            queryProductDetails(showMessage = false)
            restorePurchases(showMessage = false)
            return
        }

        billingClient.startConnection(object : BillingClientStateListener {
            override fun onBillingSetupFinished(billingResult: BillingResult) {
                val ready = billingResult.responseCode == BillingClient.BillingResponseCode.OK
                _state.value = _state.value.copy(
                    messageResId = if (ready) null else R.string.pro_message_unavailable
                )
                if (ready) {
                    queryProductDetails(showMessage = false)
                    restorePurchases(showMessage = false)
                }
            }

            override fun onBillingServiceDisconnected() = Unit
        })
    }

    fun purchase(
        activity: Activity,
        tier: ProPurchaseTier = ProPurchaseTier.BASE,
        source: String = "other"
    ) {
        val currentState = _state.value
        if (currentState.isPurchaseInProgress) return
        if (
            !canPurchaseProTier(
                tier = tier,
                isProUnlocked = currentState.isProUnlocked,
                ownedProductIds = currentState.ownedProductIds
            )
        ) {
            _state.value = _state.value.copy(messageResId = R.string.pro_message_already_active)
            return
        }
        if (!billingClient.isReady) {
            connect()
            _state.value = _state.value.copy(messageResId = R.string.pro_message_unavailable)
            return
        }

        val details = productDetailsById[tier.productId]
        if (details == null) {
            queryProductDetails(showMessage = true)
            return
        }

        val productParamsBuilder = BillingFlowParams.ProductDetailsParams.newBuilder()
            .setProductDetails(details)
        details.oneTimePurchaseOfferDetailsList?.firstOrNull()?.offerToken?.takeIf { it.isNotBlank() }?.let {
            productParamsBuilder.setOfferToken(it)
        }

        val flowParams = BillingFlowParams.newBuilder()
            .setProductDetailsParamsList(listOf(productParamsBuilder.build()))
            .build()

        _state.value = _state.value.copy(
            isPurchaseInProgress = true,
            messageResId = null
        )
        synchronized(pendingLock) {
            pendingSource = source
            pendingTier = tier
        }
        val result = billingClient.launchBillingFlow(activity, flowParams)
        if (result.responseCode != BillingClient.BillingResponseCode.OK) {
            logPendingResult("failed")
            _state.value = _state.value.copy(
                isPurchaseInProgress = false,
                messageResId = R.string.pro_message_purchase_open_failed
            )
        }
    }

    /** Asks again when the app is back in front, until a payment that takes its time is through. */
    fun refreshPendingPurchase() {
        if (awaitsPayment && !_state.value.isPurchaseInProgress) restorePurchases(showMessage = false)
    }

    fun restorePurchases(showMessage: Boolean = true) {
        if (!billingClient.isReady) {
            connect()
            if (showMessage) {
                _state.value = _state.value.copy(messageResId = R.string.pro_message_unavailable)
            }
            return
        }

        val params = QueryPurchasesParams.newBuilder()
            .setProductType(BillingClient.ProductType.INAPP)
            .build()
        billingClient.queryPurchasesAsync(params) { billingResult, purchases ->
            if (billingResult.responseCode == BillingClient.BillingResponseCode.OK) {
                if (BuildConfig.DEBUG) {
                    Log.i(
                        TAG,
                        "Purchase restore returned=" +
                            purchases.joinToString(prefix = "[", postfix = "]") { purchase ->
                                "${@Suppress("DEPRECATION") purchase.products}:${purchase.purchaseState}"
                            }
                    )
                }
                val activePurchases = purchases.filter(::isActiveProPurchase)
                val ownedProductIds = activePurchases
                    .flatMap { @Suppress("DEPRECATION") it.products }
                    .filterTo(linkedSetOf(), ProPurchaseTier.productIds::contains)
                val hasPro = activePurchases.isNotEmpty()
                awaitsPayment = purchases.any { it.purchaseState == Purchase.PurchaseState.PENDING }
                // A purchase that was PENDING when it was started completes later; it shows up here.
                val awaited = synchronized(pendingLock) { pendingTier?.productId }
                if (awaited != null && activePurchases.any { @Suppress("DEPRECATION") (awaited in it.products) }) {
                    logPendingResult("completed")
                }
                _state.value = _state.value.copy(
                    isPurchaseStatusVerified = true,
                    ownedProductIds = ownedProductIds
                )
                if (hasPro) {
                    handlePurchases(activePurchases, showUnlockMessage = showMessage)
                } else {
                    lockPro()
                }
                if (showMessage && !hasPro) {
                    _state.value = _state.value.copy(messageResId = R.string.pro_message_restore_missing)
                }
            } else if (showMessage) {
                _state.value = _state.value.copy(messageResId = R.string.pro_message_restore_failed)
            }
        }
    }

    fun clearMessage() {
        _state.value = _state.value.copy(messageResId = null)
    }

    override fun onPurchasesUpdated(billingResult: BillingResult, purchases: MutableList<Purchase>?) {
        when (billingResult.responseCode) {
            BillingClient.BillingResponseCode.OK -> {
                if (!purchases.isNullOrEmpty()) {
                    if (purchases.any(::isActiveProPurchase)) {
                        logPendingResult("completed")
                    } else if (purchases.any { it.purchaseState == Purchase.PurchaseState.PENDING }) {
                        // Paid later, in cash for example. Nothing is owned yet, and nothing is lost either.
                        logPendingResult("pending", clear = false)
                        awaitsPayment = true
                        _state.value = _state.value.copy(
                            isPurchaseInProgress = false,
                            messageResId = R.string.pro_message_pending_confirmation
                        )
                        return
                    }
                    handlePurchases(purchases, showUnlockMessage = true)
                }
            }
            BillingClient.BillingResponseCode.USER_CANCELED -> {
                logPendingResult("canceled")
                _state.value = _state.value.copy(
                    isPurchaseInProgress = false,
                )
            }
            else -> {
                logPendingResult("failed")
                _state.value = _state.value.copy(
                    isPurchaseInProgress = false,
                    messageResId = R.string.pro_message_purchase_failed
                )
            }
        }
    }

    /** Logs the result of the flow started by [purchase] once, then clears it. No-op otherwise. */
    private fun logPendingResult(result: String, clear: Boolean = true) {
        val source: String
        val tier: ProPurchaseTier
        synchronized(pendingLock) {
            source = pendingSource ?: return
            tier = pendingTier ?: return
            if (clear) {
                pendingSource = null
                pendingTier = null
            }
        }
        AppAnalytics.logProPurchaseResult(source, tier.name.lowercase(), result)
    }

    private fun queryProductDetails(showMessage: Boolean) {
        productDetailsById = emptyMap()
        _state.value = _state.value.copy(
            isProductLoading = true,
            isProductAvailable = false,
            productPrice = null,
            products = emptyList(),
            messageResId = null
        )

        val products = ProPurchaseTier.entries.map { tier ->
            QueryProductDetailsParams.Product.newBuilder()
                .setProductId(tier.productId)
                .setProductType(BillingClient.ProductType.INAPP)
                .build()
        }
        val params = QueryProductDetailsParams.newBuilder()
            .setProductList(products)
            .build()

        billingClient.queryProductDetailsAsync(params) { billingResult, result ->
            if (billingResult.responseCode != BillingClient.BillingResponseCode.OK) {
                Log.w(TAG, "Product details query failed: code=${billingResult.responseCode}, message=${billingResult.debugMessage}")
                _state.value = _state.value.copy(
                    isProductLoading = false,
                    isProductAvailable = false,
                    messageResId = if (showMessage) R.string.pro_message_unavailable else null
                )
                return@queryProductDetailsAsync
            }

            val returnedDetails = result.productDetailsList
                .filter { it.productId in ProPurchaseTier.productIds }
                .associateBy(ProductDetails::getProductId)
            if (BuildConfig.DEBUG) {
                Log.i(
                    TAG,
                    "Product query fetched=${returnedDetails.keys}; " +
                        "unfetched=${result.unfetchedProductList.joinToString(prefix = "[", postfix = "]") {
                            "${it.productId}:${it.statusCode}"
                        }}"
                )
            }
            val offers = ProPurchaseTier.entries.mapNotNull { tier ->
                val details = returnedDetails[tier.productId] ?: return@mapNotNull null
                val price = details.oneTimePurchaseOfferDetailsList
                    ?.firstOrNull()
                    ?.formattedPrice
                    ?: details.oneTimePurchaseOfferDetails?.formattedPrice
                    ?: return@mapNotNull null
                ProProductOffer(
                    tier = tier,
                    title = details.title,
                    formattedPrice = price
                )
            }
            if (BuildConfig.DEBUG) {
                Log.i(
                    TAG,
                    "Eligible Pro offers=${offers.joinToString { "${it.tier.productId}:${it.formattedPrice}" }}"
                )
            }
            val baseOffer = offers.firstOrNull { it.tier == ProPurchaseTier.BASE }
            if (baseOffer == null) {
                Log.w(
                    TAG,
                    "Base Pro product details missing. Returned products=${result.productDetailsList.map { it.productId }}"
                )
                productDetailsById = returnedDetails
                _state.value = _state.value.copy(
                    isProductLoading = false,
                    isProductAvailable = false,
                    productPrice = null,
                    products = offers,
                    messageResId = if (showMessage) R.string.pro_message_unavailable else null
                )
                return@queryProductDetailsAsync
            }

            productDetailsById = returnedDetails
            _state.value = _state.value.copy(
                isProductLoading = false,
                isProductAvailable = true,
                productPrice = baseOffer.formattedPrice,
                products = offers,
                messageResId = null
            )
        }
    }

    private fun handlePurchases(purchases: List<Purchase>, showUnlockMessage: Boolean) {
        val activePurchases = purchases.filter(::isActiveProPurchase)
        val ownedProductIds = activePurchases
            .flatMap { @Suppress("DEPRECATION") it.products }
            .filterTo(linkedSetOf(), ProPurchaseTier.productIds::contains)
        _state.value = _state.value.copy(ownedProductIds = ownedProductIds)

        activePurchases.forEach { purchase ->
            if (purchase.isAcknowledged) {
                unlockPro(showUnlockMessage)
            } else {
                val params = AcknowledgePurchaseParams.newBuilder()
                    .setPurchaseToken(purchase.purchaseToken)
                    .build()
                billingClient.acknowledgePurchase(params) { result ->
                    if (result.responseCode == BillingClient.BillingResponseCode.OK) {
                        unlockPro(showUnlockMessage)
                    } else {
                        _state.value = _state.value.copy(
                            isPurchaseInProgress = false,
                            messageResId = R.string.pro_message_pending_confirmation
                        )
                    }
                }
            }
        }
    }

    private fun unlockPro(showMessage: Boolean) {
        scope.launch {
            val wasUnlocked = preferences.proUnlocked.first()
            preferences.setProUnlocked(true)
            if (!wasUnlocked) {
                preferences.setThemeMode(ThemeMode.PRO)
            }
            _state.value = _state.value.copy(
                isProUnlocked = true,
                isPurchaseInProgress = false,
                messageResId = if (showMessage) R.string.pro_message_active else null
            )
        }
    }

    private fun lockPro() {
        scope.launch {
            preferences.setProUnlocked(false)
            _state.value = _state.value.copy(
                isProUnlocked = false,
                isPurchaseInProgress = false,
                ownedProductIds = emptySet()
            )
        }
    }

    private fun isActiveProPurchase(purchase: Purchase): Boolean {
        return purchase.purchaseState == Purchase.PurchaseState.PURCHASED &&
            // Purchase.products is deprecated; productsList returns a different type, so the id list is kept as-is.
            @Suppress("DEPRECATION") purchase.products.any(ProPurchaseTier.productIds::contains)
    }

    companion object {
        @Volatile
        private var instance: ProPurchaseManager? = null

        fun getInstance(context: Context): ProPurchaseManager {
            return instance ?: synchronized(this) {
                instance ?: ProPurchaseManager(context).also { instance = it }
            }
        }
    }
}
