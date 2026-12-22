package com.sbro.emucorer.ui.common

import java.text.Normalizer
import java.util.Locale

internal fun String.normalizedSearchText(): String = Normalizer.normalize(this, Normalizer.Form.NFKC)
    .lowercase(Locale.ROOT)
    .replace(Regex("[\\p{Punct}\\s]+"), " ")
    .trim()
