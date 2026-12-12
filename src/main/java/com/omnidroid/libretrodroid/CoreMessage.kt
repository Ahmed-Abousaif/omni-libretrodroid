package com.omnidroid.libretrodroid

/** Text a core wants to show the player, such as a missing file or a setting that needs a restart. */
data class CoreMessage(val text: String, val durationMillis: Int)
