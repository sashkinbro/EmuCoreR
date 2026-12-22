package com.sbro.emucorer.ui.common

import android.app.Activity
import android.content.Context
import android.content.ContextWrapper

internal tailrec fun Context.findHostActivity(): Activity? = when (this) {
    is Activity -> this
    is ContextWrapper -> baseContext.findHostActivity()
    else -> null
}
